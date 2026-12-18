package org.qtproject.example.appTeleLoc;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;
import org.qtproject.qt.android.bindings.QtActivity;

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
        super.onCreate(null);
        Log.d(TAG, "@@@ [Java Activity] Главное окно запущено. Стартуем службу связи...");

        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        try {
            Context appContext = getApplicationContext();
            Intent serviceIntent = new Intent(appContext, TeleLocService.class);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                appContext.startForegroundService(serviceIntent);
            } else {
                appContext.startService(serviceIntent);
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
    }

    @Override
    protected void onResume() {
        super.onResume();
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
