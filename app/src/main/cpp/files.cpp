#include "files.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <limits>
#include <new>
#include <utility>

#include <dirent.h>
#include <cstring>
#include <strings.h>
#include <algorithm>


namespace files {

    namespace {
        constexpr size_t SMALL_BIG_BORDER = 64u * 1024u; // 64 КБ
    }

    bool FastFile::remove(const char* path) noexcept {
        if (!path || path[0] == '\0') return false;
        return unlink(path) == 0;
    }

    FastFile::FastFile(const char* path) noexcept {
        if (!path || path[0] == '\0') {
            setError(FileError::InvalidArgument);
            return;
        }

        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            setError(FileError::OpenFailed);
            return;
        }

        struct stat st{};
        if (fstat(fd, &st) != 0) {
            close(fd);
            setError(FileError::StatFailed);
            return;
        }

        if (!S_ISREG(st.st_mode)) {
            close(fd);
            setError(FileError::NotRegularFile);
            return;
        }

        if (st.st_size == 0) {
            close(fd);
            mix = packMix(0, false, false, StorageKind::Empty, FileError::Ok);
            return;
        }

        if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) > static_cast<uint64_t>(MAX_FILE_SIZE)) {
            close(fd);
            setError(FileError::MapFailed);
            return;
        }

        const auto fileSize = static_cast<size_t>(st.st_size);

        if (fileSize <= SMALL_BIG_BORDER) {
            auto* buffer = new (std::nothrow) uint8_t[fileSize];
            if (buffer) {
                size_t totalRead = 0;
                bool readOk = true;

                while (totalRead < fileSize) {
                    const ssize_t bytesRead = read(fd, buffer + totalRead, fileSize - totalRead);
                    if (bytesRead < 0) {
                        if (errno == EINTR) continue;
                        readOk = false;
                        break;
                    }
                    if (bytesRead == 0) {
                        readOk = false;
                        break;
                    }
                    totalRead += static_cast<size_t>(bytesRead);
                }

                close(fd);

                if (readOk && totalRead == fileSize) {
                    ptr = buffer;
                    mix = packMix(fileSize, false, false, StorageKind::Heap, FileError::Ok);
                    return;
                }

                delete[] buffer;
                setError(FileError::ReadFailed);
                return;
            }
        }

        void* mapped = mmap(nullptr, fileSize, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);

        if (mapped == MAP_FAILED) {
            setError(FileError::MapFailed);
            return;
        }

        madvise(mapped, fileSize, MADV_SEQUENTIAL);

        ptr = mapped;
        mix = packMix(fileSize, false, false, StorageKind::MMap, FileError::Ok);
    }

    FastFile::FastFile(const char* path, size_t size, bool autoFlush) noexcept {
        if (!path || path[0] == '\0') {
            setError(FileError::InvalidArgument);
            return;
        }

        if (size > MAX_FILE_SIZE || static_cast<uint64_t>(size) > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) {
            setError(FileError::TruncateFailed);
            return;
        }

        const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0) {
            setError(FileError::OpenFailed);
            return;
        }

        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            close(fd);
            setError(FileError::TruncateFailed);
            return;
        }

        if (size == 0) {
            close(fd);
            mix = packMix(0, true, autoFlush, StorageKind::Empty, FileError::Ok);
            return;
        }

        void* mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);

        if (mapped == MAP_FAILED) {
            setError(FileError::MapFailed);
            return;
        }

        ptr = mapped;
        mix = packMix(size, true, autoFlush, StorageKind::MMap, FileError::Ok);
    }

    FastFile::FastFile(FastFile&& other) noexcept :
            ptr(std::exchange(other.ptr, nullptr)),
            mix(std::exchange(other.mix, 0)) {}

    FastFile& FastFile::operator=(FastFile&& other) noexcept {
        if (this != &other) {
            release();
            ptr = std::exchange(other.ptr, nullptr);
            mix = std::exchange(other.mix, 0);
        }
        return *this;
    }

    FastFile::~FastFile() noexcept {
        release();
    }

    void FastFile::release() noexcept {
        if ((mix & AUTOFLUSH_BIT) != 0) flush();

        const StorageKind kind = storageKind();
        const size_t len = size();

        if (kind == StorageKind::Heap) {
            delete[] static_cast<uint8_t*>(ptr);
        } else if (kind == StorageKind::MMap) {
            if (ptr && len > 0) {
                munmap(ptr, len);
            }
        }

        ptr = nullptr;
        mix = 0;
    }

    bool FastFile::flush() noexcept {
        const size_t len = size();
        if (!isWritable() || !ptr || len == 0 || storageKind() != StorageKind::MMap) {
            return true;
        }
        if (msync(ptr, len, MS_SYNC) != 0) {
            setError(FileError::FlushFailed);
            return false;
        }
        return true;
    }



    namespace {
        std::string activePath;
        std::vector<char> nameArena;
        std::vector<DirEntry> dirEntries;
    }

    bool scanDir(std::string_view dirPath, bool withStat) noexcept {
        dirEntries.clear();
        nameArena.clear();

        if (dirPath.empty()) {
            activePath.clear();
            return false;
        }

        activePath.assign(dirPath);

        DIR* dir = opendir(activePath.c_str());
        if (!dir) return false;

        if (nameArena.capacity() == 0) nameArena.reserve(16 * 1024);
        if (dirEntries.capacity() == 0) dirEntries.reserve(256);

        const int dfd = dirfd(dir);
        struct dirent* ent = nullptr;

        while ((ent = readdir(dir)) != nullptr) {
            const char* dname = ent->d_name;

            if (*dname == '.' && (*(dname + 1) == '\0' || (*(dname + 1) == '.' && *(dname + 2) == '\0'))) {
                continue;
            }

            bool isDir = false;
            bool hasStat = false;
            struct stat st{};

            if (ent->d_type == DT_DIR) {
                isDir = true;
            } else if (ent->d_type != DT_REG) {
                if (fstatat(dfd, dname, &st, 0) != 0) continue;
                hasStat = true;
                if (S_ISDIR(st.st_mode)) {
                    isDir = true;
                } else if (!S_ISREG(st.st_mode)) {
                    continue;
                }
            }

            const size_t rawLen = std::strlen(dname);
            if (rawLen == 0 || rawLen > UINT16_MAX) continue;
            if (nameArena.size() + rawLen + 1 > UINT32_MAX) break;

            uint64_t fileSize = 0;
            int64_t modTime = 0;

            if (withStat && !isDir) {
                if (!hasStat && fstatat(dfd, dname, &st, 0) == 0) {
                    hasStat = true;
                }
                if (hasStat) {
                    fileSize = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
                    modTime = static_cast<int64_t>(st.st_mtime);
                }
            }

            const auto offset = static_cast<uint32_t>(nameArena.size());
            nameArena.resize(offset + rawLen + 1);
            std::memcpy(nameArena.data() + offset, dname, rawLen + 1);

            dirEntries.push_back(DirEntry{
                .size = fileSize,
                .mtime = modTime,
                .offset = offset,
                .len = static_cast<uint16_t>(rawLen),
                .isDir = isDir
            });
        }

        closedir(dir);
        return true;
    }

    void clearDir() noexcept {
        dirEntries.clear();
        nameArena.clear();
        activePath.clear();
    }

    size_t dirSize() noexcept {
        return dirEntries.size();
    }

    std::string_view currentDir() noexcept {
        return activePath;
    }

    std::span<DirEntry> getEntries() noexcept {
        return dirEntries;
    }

    std::span<const char> getNameArena() noexcept {
        return nameArena;
    }

    const DirEntry& getEntry(size_t index) noexcept {
        return dirEntries[index];
    }

    std::string_view getEntryName(size_t index) noexcept {
        const DirEntry& e = dirEntries[index];
        return { nameArena.data() + e.offset, e.len };
    }

    std::string getEntryFullPath(size_t index) {
        const std::string_view n = getEntryName(index);
        const bool needSlash = !activePath.empty() && activePath.back() != '/';

        std::string result;
        result.reserve(activePath.size() + (needSlash ? 1 : 0) + n.size());
        result.append(activePath);
        if (needSlash) result.push_back('/');
        result.append(n);
        return result;
    }

}
