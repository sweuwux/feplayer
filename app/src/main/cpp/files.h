#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace files {

    enum class FileError : uint8_t {
        Ok = 0,
        InvalidArgument,
        OpenFailed,
        StatFailed,
        NotRegularFile,
        ReadFailed,
        MapFailed,
        TruncateFailed,
        FlushFailed
    };

    // 16 байт
    class FastFile {
    public:
        // Удалить по пути
        static bool remove(const char* path) noexcept;

        // Открыть существующий файл для чтения (куча для <= 64 КБ, mmap для > 64 КБ)
        explicit FastFile(const char* path) noexcept;

        // Создать/перезаписать файл заданного размера
        FastFile(const char* path, size_t size, bool autoFlush = false) noexcept;

        ~FastFile() noexcept;

        FastFile(const FastFile&) = delete;
        FastFile& operator=(const FastFile&) = delete;

        FastFile(FastFile&& other) noexcept;
        FastFile& operator=(FastFile&& other) noexcept;

        explicit operator bool() const noexcept { return (mix & KIND_FIELD_MASK) != 0; }
        bool isValid() const noexcept { return (mix & KIND_FIELD_MASK) != 0; }
        bool isWritable() const noexcept { return (mix & WRITABLE_BIT) != 0; }

        uint8_t* data() noexcept { return static_cast<uint8_t*>(ptr); }
        const uint8_t* data() const noexcept { return static_cast<const uint8_t*>(ptr); }
        size_t size() const noexcept { return mix & SIZE_MASK; }

        std::span<uint8_t> span() noexcept {
            return { static_cast<uint8_t*>(ptr), size() };
        }
        std::span<const uint8_t> span() const noexcept {
            return { static_cast<const uint8_t*>(ptr), size() };
        }

        FileError error() const noexcept {
            return static_cast<FileError>((mix >> ERR_SHIFT) & ERR_MASK);
        }

        // Принудительно сбросить изменения из памяти на накопитель
        bool flush() noexcept;

    private:
        enum class StorageKind : uint8_t {
            None  = 0,
            Empty = 1,
            Heap  = 2,
            MMap  = 3
        };

        static constexpr size_t META_BITS       = 8;
        static constexpr size_t SIZE_BITS       = sizeof(size_t) * 8 - META_BITS;
        static constexpr size_t MAX_FILE_SIZE   = (size_t{1} << SIZE_BITS) - size_t{1};
        static constexpr size_t SIZE_MASK       = MAX_FILE_SIZE;

        static constexpr size_t WRITABLE_BIT    = size_t{1} << SIZE_BITS;
        static constexpr size_t AUTOFLUSH_BIT   = size_t{1} << (SIZE_BITS + 1);

        static constexpr size_t KIND_SHIFT      = SIZE_BITS + 2;
        static constexpr size_t KIND_MASK       = size_t{0x3};
        static constexpr size_t KIND_FIELD_MASK = KIND_MASK << KIND_SHIFT;

        static constexpr size_t ERR_SHIFT       = SIZE_BITS + 4;
        static constexpr size_t ERR_MASK        = size_t{0xF};
        static constexpr size_t ERR_FIELD_MASK  = ERR_MASK << ERR_SHIFT;

        StorageKind storageKind() const noexcept {
            return static_cast<StorageKind>((mix >> KIND_SHIFT) & KIND_MASK);
        }

        void setError(FileError e) noexcept {
            mix = (mix & ~ERR_FIELD_MASK) | (static_cast<size_t>(e) << ERR_SHIFT);
        }

        static constexpr size_t packMix(
                size_t fileSize,
                bool isWrite,
                bool isAutoFlush,
                StorageKind storage,
                FileError fileErr
        ) noexcept {
            return (fileSize & SIZE_MASK)
                   | (isWrite     ? WRITABLE_BIT  : size_t{0})
                   | (isAutoFlush ? AUTOFLUSH_BIT : size_t{0})
                   | (static_cast<size_t>(storage) << KIND_SHIFT)
                   | (static_cast<size_t>(fileErr) << ERR_SHIFT);
        }

        void release() noexcept;

        void* ptr = nullptr;
        size_t mix = 0;
    };



    struct DirEntry {
        uint64_t size = 0;
        int64_t mtime = 0;
        uint32_t offset = 0;
        uint16_t len = 0;
        bool isDir = false;
    };

    // Сканирует всю папку по пути
    bool scanDir(std::string_view dirPath, bool withStat = false) noexcept;

    void clearDir() noexcept;

    size_t dirSize() noexcept;
    std::string_view currentDir() noexcept;

    std::span<DirEntry> getEntries() noexcept;
    std::span<const char> getNameArena() noexcept;

    const DirEntry& getEntry(size_t index) noexcept;
    std::string_view getEntryName(size_t index) noexcept;
    std::string getEntryFullPath(size_t index);

}