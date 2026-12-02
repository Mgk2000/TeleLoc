package org.qtproject.example.appTeleLoc;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;

import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import org.qtproject.qt.android.bindings.QtActivity;
import android.view.View;

import android.view.WindowManager;
public class TeleLocActivity extends QtActivity {
    private static final String TAG = "TeleLocActivity";
    private final BroadcastReceiver unfreezeReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            // Прием Broadcast заставляет Android снять cgroups freezer с основного процесса
        }
    };
    @Override
    public void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Log.d(TAG, "@@@ [Java Activity] Главное окно запущенно. Стартуем службу связи...");
        // ЖЕЛЕЗНЫЙ ЗАПРЕТ: Заставляем окно Android всегда держать экран включенным!
                // Этот флаг намертво блокирует датчик приближения (уха) и не даёт экрану тухнуть,
                // а звуку — отключаться или затихать во время разговора.
        getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        try {
            Context appContext = getApplicationContext();
            Intent serviceIntent = new Intent(appContext, TeleLocService.class);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                appContext.startForegroundService(serviceIntent);
            } else {
                appContext.startService(serviceIntent);
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
                setShowWhenLocked(true);
                setTurnScreenOn(true);
            } else {
                getWindow().addFlags(WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED
                    | WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON
                    | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            }
            setupWakeFlags();

            IntentFilter filter = new IntentFilter(getPackageName() + ".UNFREEZE");
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(unfreezeReceiver, filter, Context.RECEIVER_NOT_EXPORTED);
            } else {
                registerReceiver(unfreezeReceiver, filter);
        }
            Log.d(TAG, "@@@ [Java Activity] Служба TeleLocService успешно запущена.");
        } catch (Exception e) {
            Log.e(TAG, "!!! [Java Activity] Ошибка запуска службы: " + e.getMessage());
        }
    }
@Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        setupWakeFlags();
        // Ваша текущая обработка нового intent...
    }

    @Override
    protected void onResume() {
        super.onResume();
        // Принудительно пинаем View при выходе из долгого фона против черного экрана Qt
        View decorView = getWindow().getDecorView();
        if (decorView != null) {
            decorView.invalidate();
            decorView.requestLayout();
        }
    }

    @Override
    protected void onDestroy() {
        try { unregisterReceiver(unfreezeReceiver); } catch (Exception ignored) {}
        super.onDestroy();
    }

    private void setupWakeFlags() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(true);
            setTurnScreenOn(true);
        } else {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED
                    | WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON
                    | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        }
    }
}
