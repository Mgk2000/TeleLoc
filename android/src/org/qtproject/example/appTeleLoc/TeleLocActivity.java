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
import android.app.AlarmManager;
import android.app.PendingIntent;
import android.view.MotionEvent;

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
            IntentFilter killFilter = new IntentFilter(ACTION_IDLE_KILL);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(idleKillReceiver, killFilter, Context.RECEIVER_NOT_EXPORTED);
            } else {
                registerReceiver(idleKillReceiver, killFilter);
            }
            scheduleIdleKill(this);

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
       scheduleIdleKill(this);
    }
    @Override
    public boolean dispatchTouchEvent(MotionEvent ev) {
    if (ev.getAction() == MotionEvent.ACTION_DOWN) {
        scheduleIdleKill(this); // Любое касание отодвигает выключение ещё на 1 час
        }
    return super.dispatchTouchEvent(ev);
    }

    @Override
    protected void onDestroy() {
        try { unregisterReceiver(unfreezeReceiver); } catch (Exception ignored) {}
        cancelIdleKill(this);
        try { unregisterReceiver(idleKillReceiver); } catch (Exception ignored) {}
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
private static final long IDLE_KILL_TIMEOUT_MS = 10 * 60 * 1000L; // 1 час
private static final String ACTION_IDLE_KILL = "org.qtproject.example.appTeleLoc.ACTION_IDLE_KILL";

private final BroadcastReceiver idleKillReceiver = new BroadcastReceiver() {
    @Override
    public void onReceive(Context context, Intent intent) {
        Log.w(TAG, "@@@ [Java Activity] Прошёл 1 час бездействия — убиваем UI-процесс, служба остаётся");
        finishAndRemoveTask();
        android.os.Process.killProcess(android.os.Process.myPid());
    }
};

public static void scheduleIdleKill(Context context) {
    if (context == null) return;
    AlarmManager am = (AlarmManager) context.getSystemService(Context.ALARM_SERVICE);
    if (am == null) return;

    Intent intent = new Intent(ACTION_IDLE_KILL);
    intent.setPackage(context.getPackageName());
    PendingIntent pi = PendingIntent.getBroadcast(
            context, 777, intent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

    long triggerAt = System.currentTimeMillis() + IDLE_KILL_TIMEOUT_MS;
    am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, triggerAt, pi);
}

public static void cancelIdleKill(Context context) {
    if (context == null) return;
    AlarmManager am = (AlarmManager) context.getSystemService(Context.ALARM_SERVICE);
    if (am == null) return;

    Intent intent = new Intent(ACTION_IDLE_KILL);
    intent.setPackage(context.getPackageName());
    PendingIntent pi = PendingIntent.getBroadcast(
            context, 777, intent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    am.cancel(pi);
}

}
