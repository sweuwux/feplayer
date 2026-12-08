package sweuwux.feplayer;

import android.Manifest;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowManager;

import androidx.activity.EdgeToEdge;
import androidx.activity.SystemBarStyle;
import androidx.annotation.NonNull;
import androidx.appcompat.app.AppCompatActivity;
import androidx.core.app.ActivityCompat;
import androidx.core.content.ContextCompat;
import androidx.core.graphics.Insets;
import androidx.core.view.ViewCompat;
import androidx.core.view.WindowInsetsCompat;

public class MainActivity extends AppCompatActivity implements SurfaceHolder.Callback {

    static {
        System.loadLibrary("feplayer");
    }

    private native void nativeSetAssetManager(android.content.res.AssetManager assetManager);
    private native void nativeInitActivity(String cacheDir);
    private native void nativeReleaseActivity();
    private native void nativeOnStoragePermissionChanged(boolean granted);

    private native void nativeOnSurfaceCreated(Surface surface);
    private native void nativeOnSurfaceChanged(int width, int height);
    private native void nativeOnSurfaceDestroyed();
    private native void nativeOnInsetsChanged(int left, int top, int right, int bottom);


    private native void nativeOnTouch(int action, int pointerId, float x, float y, float pressure);
    private native void nativeOnKey(int action, int keyCode, int unicode);
    private native void nativeOnBackPressed();


    @Override
    protected void onCreate(Bundle savedInstanceState) {
        EdgeToEdge.enable(
                this,
                SystemBarStyle.dark(Color.TRANSPARENT),
                SystemBarStyle.dark(Color.TRANSPARENT)
        );
        super.onCreate(savedInstanceState);

        nativeSetAssetManager(getAssets());
        nativeInitActivity(getCacheDir().getAbsolutePath());
        nativeOnStoragePermissionChanged(hasAllFilesAccess());

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            getWindow().getAttributes().layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        }

        SurfaceView surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        setContentView(surfaceView);

        getOnBackPressedDispatcher().addCallback(this, new androidx.activity.OnBackPressedCallback(true) {
            @Override
            public void handleOnBackPressed() {
                nativeOnBackPressed();
            }
        });

        ViewCompat.setOnApplyWindowInsetsListener(surfaceView, (v, windowInsets) -> {
            Insets insets = windowInsets.getInsets(
                    WindowInsetsCompat.Type.systemBars() | WindowInsetsCompat.Type.displayCutout()
            );
            nativeOnInsetsChanged(insets.left, insets.top, insets.right, insets.bottom);
            return WindowInsetsCompat.CONSUMED;
        });
    }

    @Override
    public boolean dispatchTouchEvent(android.view.MotionEvent event) {
        int actionMasked = event.getActionMasked();
        int pointerIndex = event.getActionIndex();

        int mappedAction = actionMasked;
        if (actionMasked == android.view.MotionEvent.ACTION_POINTER_DOWN) {
            mappedAction = android.view.MotionEvent.ACTION_DOWN;
        } else if (actionMasked == android.view.MotionEvent.ACTION_POINTER_UP) {
            mappedAction = android.view.MotionEvent.ACTION_UP;
        }

        if (actionMasked == android.view.MotionEvent.ACTION_MOVE) {
            int count = event.getPointerCount();
            for (int i = 0; i < count; i++) {
                nativeOnTouch(mappedAction, event.getPointerId(i), event.getX(i), event.getY(i), event.getPressure(i));
            }
        } else {
            nativeOnTouch(mappedAction, event.getPointerId(pointerIndex), event.getX(pointerIndex), event.getY(pointerIndex), event.getPressure(pointerIndex));
        }
        return true;
    }

    @Override
    public boolean onKeyDown(int keyCode, android.view.KeyEvent event) {
        if (keyCode == android.view.KeyEvent.KEYCODE_VOLUME_UP || keyCode == android.view.KeyEvent.KEYCODE_VOLUME_DOWN) {
            return super.onKeyDown(keyCode, event);
        }
        nativeOnKey(0, keyCode, event.getUnicodeChar());
        return true;
    }

    @Override
    public boolean onKeyUp(int keyCode, android.view.KeyEvent event) {
        if (keyCode == android.view.KeyEvent.KEYCODE_VOLUME_UP || keyCode == android.view.KeyEvent.KEYCODE_VOLUME_DOWN) {
            return super.onKeyUp(keyCode, event);
        }
        nativeOnKey(1, keyCode, event.getUnicodeChar());
        return true;
    }



    @Override
    protected void onResume() {
        super.onResume();
        nativeOnStoragePermissionChanged(hasAllFilesAccess());
    }

    @Override
    protected void onDestroy() {
        if (isFinishing()) {
            stopService(new Intent(this, PlaybackService.class));
        }
        nativeReleaseActivity();
        super.onDestroy();
    }

    public boolean hasAllFilesAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return Environment.isExternalStorageManager();
        }
        return ContextCompat.checkSelfPermission(
                this,
                Manifest.permission.WRITE_EXTERNAL_STORAGE
        ) == PackageManager.PERMISSION_GRANTED;
    }

    public void requestAllFilesAccess() {
        runOnUiThread(() -> {
            if (hasAllFilesAccess()) {
                nativeOnStoragePermissionChanged(true);
                return;
            }

            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                try {
                    Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                    intent.setData(Uri.parse("package:" + getPackageName()));
                    startActivity(intent);
                } catch (Exception e) {
                    Intent intent = new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION);
                    startActivity(intent);
                }
            } else {
                ActivityCompat.requestPermissions(
                        this,
                        new String[]{
                                Manifest.permission.READ_EXTERNAL_STORAGE,
                                Manifest.permission.WRITE_EXTERNAL_STORAGE
                        },
                        1001
                );
            }
        });
    }



    @Override
    public void onRequestPermissionsResult(int requestCode, @NonNull String[] permissions, @NonNull int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == 1001) {
            nativeOnStoragePermissionChanged(hasAllFilesAccess());
        }
    }

    @Override
    public void surfaceCreated(@NonNull SurfaceHolder holder) {
        nativeOnSurfaceCreated(holder.getSurface());
    }

    @Override
    public void surfaceChanged(@NonNull SurfaceHolder holder, int format, int width, int height) {
        nativeOnSurfaceChanged(width, height);
    }

    @Override
    public void surfaceDestroyed(@NonNull SurfaceHolder holder) {
        nativeOnSurfaceDestroyed();
    }
}
