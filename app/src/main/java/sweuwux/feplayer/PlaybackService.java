package sweuwux.feplayer;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.IBinder;

public class PlaybackService extends Service {
    private static final String CHANNEL_ID = "feplayer_playback";
    private static final int NOTIF_ID = 1001;

    private static final String ACTION_PLAY  = "sweuwux.feplayer.PLAY";
    private static final String ACTION_PAUSE = "sweuwux.feplayer.PAUSE";
    private static final String ACTION_PREV  = "sweuwux.feplayer.PREV";
    private static final String ACTION_NEXT  = "sweuwux.feplayer.NEXT";
    private static final String ACTION_STOP  = "sweuwux.feplayer.STOP";

    private static volatile byte[] sharedCoverBytes = null;
    private static Bitmap cachedCoverBitmap = null;
    private static byte[] lastDecodedRef = null;

    private MediaSession mediaSession;

    public static void syncState(
            Context ctx, boolean playing, String title, String artist,
            long posMs, long durMs, byte[] cover
    ) {
        if (ctx == null) return;
        sharedCoverBytes = cover;

        Intent intent = new Intent(ctx, PlaybackService.class);
        intent.putExtra("playing", playing);
        intent.putExtra("title", title != null ? title : "");
        intent.putExtra("artist", artist != null ? artist : "");
        intent.putExtra("posMs", posMs);
        intent.putExtra("durMs", durMs);

        if (playing) {
            ctx.startForegroundService(intent);
        } else {
            ctx.startService(intent);
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        NotificationChannel ch = new NotificationChannel(
                CHANNEL_ID, "Playback", NotificationManager.IMPORTANCE_LOW
        );
        ch.setShowBadge(false);
        getSystemService(NotificationManager.class).createNotificationChannel(ch);

        mediaSession = new MediaSession(this, "FePlayerSession");
        mediaSession.setCallback(new MediaSession.Callback() {
            @Override public void onPlay() { nativeOnPlay(); }
            @Override public void onPause() { nativeOnPause(); }
            @Override public void onSkipToPrevious() { nativeOnPrev(); }
            @Override public void onSkipToNext() { nativeOnNext(); }
            @Override public void onSeekTo(long pos) { nativeOnSeek(pos / 1000.0f); }
            @Override public void onStop() {
                nativeOnPause();
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
            }
        });
        mediaSession.setActive(true);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null) return START_NOT_STICKY;

        String action = intent.getAction();
        if (ACTION_PLAY.equals(action))  { nativeOnPlay();  return START_NOT_STICKY; }
        if (ACTION_PAUSE.equals(action)) { nativeOnPause(); return START_NOT_STICKY; }
        if (ACTION_PREV.equals(action))  { nativeOnPrev();  return START_NOT_STICKY; }
        if (ACTION_NEXT.equals(action))  { nativeOnNext();  return START_NOT_STICKY; }
        if (ACTION_STOP.equals(action)) {
            nativeOnPause();
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
            return START_NOT_STICKY;
        }

        boolean playing = intent.getBooleanExtra("playing", false);
        String title = intent.getStringExtra("title");
        String artist = intent.getStringExtra("artist");
        long posMs = intent.getLongExtra("posMs", 0L);
        long durMs = intent.getLongExtra("durMs", 0L);

        byte[] raw = sharedCoverBytes;
        if (raw != lastDecodedRef) {
            lastDecodedRef = raw;
            if (raw != null && raw.length > 0) {
                BitmapFactory.Options opts = new BitmapFactory.Options();
                opts.inSampleSize = raw.length > 512 * 1024 ? 2 : 1;
                cachedCoverBitmap = BitmapFactory.decodeByteArray(raw, 0, raw.length, opts);
            } else {
                cachedCoverBitmap = null;
            }
        }

        MediaMetadata.Builder meta = new MediaMetadata.Builder()
                .putString(MediaMetadata.METADATA_KEY_TITLE, title)
                .putString(MediaMetadata.METADATA_KEY_ARTIST, artist)
                .putLong(MediaMetadata.METADATA_KEY_DURATION, durMs);
        if (cachedCoverBitmap != null) {
            meta.putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, cachedCoverBitmap);
        }
        mediaSession.setMetadata(meta.build());

        long actions = PlaybackState.ACTION_PLAY
                | PlaybackState.ACTION_PAUSE
                | PlaybackState.ACTION_PLAY_PAUSE
                | PlaybackState.ACTION_SKIP_TO_PREVIOUS
                | PlaybackState.ACTION_SKIP_TO_NEXT
                | PlaybackState.ACTION_SEEK_TO
                | PlaybackState.ACTION_STOP;

        int state = playing ? PlaybackState.STATE_PLAYING : PlaybackState.STATE_PAUSED;
        mediaSession.setPlaybackState(
                new PlaybackState.Builder()
                        .setActions(actions)
                        .setState(state, posMs, playing ? 1.0f : 0.0f)
                        .build()
        );

        Notification notif = buildNotification(playing, title, artist, cachedCoverBitmap);
        startForeground(NOTIF_ID, notif);
        return START_NOT_STICKY;
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        nativeOnPause();
        stopForeground(STOP_FOREGROUND_REMOVE);
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm != null) {
            nm.cancel(NOTIF_ID);
        }
        stopSelf();
        super.onTaskRemoved(rootIntent);
    }

    private Notification buildNotification(boolean playing, String title, String artist, Bitmap cover) {
        PendingIntent contentPi = PendingIntent.getActivity(
                this, 0, new Intent(this, MainActivity.class),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE
        );
        PendingIntent prevPi = PendingIntent.getService(
                this, 1, new Intent(this, PlaybackService.class).setAction(ACTION_PREV),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE
        );
        PendingIntent togglePi = PendingIntent.getService(
                this, 2, new Intent(this, PlaybackService.class).setAction(playing ? ACTION_PAUSE : ACTION_PLAY),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE
        );
        PendingIntent nextPi = PendingIntent.getService(
                this, 3, new Intent(this, PlaybackService.class).setAction(ACTION_NEXT),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE
        );

        int playIcon = playing ? android.R.drawable.ic_media_pause : android.R.drawable.ic_media_play;

        return new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle(title)
                .setContentText(artist)
                .setContentIntent(contentPi)
                .setLargeIcon(cover)
                .setOngoing(playing)
                .addAction(new Notification.Action.Builder(android.R.drawable.ic_media_previous, "", prevPi).build())
                .addAction(new Notification.Action.Builder(playIcon, "", togglePi).build())
                .addAction(new Notification.Action.Builder(android.R.drawable.ic_media_next, "", nextPi).build())
                .setStyle(new Notification.MediaStyle()
                        .setMediaSession(mediaSession.getSessionToken())
                        .setShowActionsInCompactView(0, 1, 2))
                .build();

    }

    @Override
    public void onDestroy() {
        nativeOnPause();
        stopForeground(STOP_FOREGROUND_REMOVE);
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm != null) {
            nm.cancel(NOTIF_ID);
        }
        if (mediaSession != null) {
            mediaSession.release();
            mediaSession = null;
        }
        sharedCoverBytes = null;
        cachedCoverBitmap = null;
        lastDecodedRef = null;
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private static native void nativeOnPlay();
    private static native void nativeOnPause();
    private static native void nativeOnPrev();
    private static native void nativeOnNext();
    private static native void nativeOnSeek(float seconds);
}