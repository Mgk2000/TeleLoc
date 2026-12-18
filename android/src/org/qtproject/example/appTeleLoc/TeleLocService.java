package org.qtproject.example.appTeleLoc;

import android.app.AlarmManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.NetworkInterface;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.time.Instant;
import android.net.wifi.WpsInfo;
import android.net.wifi.p2p.WifiP2pConfig;
import android.net.wifi.p2p.WifiP2pDevice;
import android.net.wifi.p2p.WifiP2pDeviceList;
import android.net.wifi.p2p.WifiP2pManager;
import java.net.InterfaceAddress;
import android.app.ActivityManager;
import android.os.Process;
import android.net.Uri;
public class TeleLocService extends android.app.Service {
    private static final String TAG = "TeleLocService";
    private static TeleLocService instance = null;
    public static TeleLocService getInstance() { return instance; }

    private static class UserInfo {
        String name = "";
        String[] ip = {"", "", ""};
        long lastPing = 0;
        boolean android = true;

        public void setName(String newName) { this.name = newName; }
    }
    private JSONObject configObj = new JSONObject();
    private final List<UserInfo> users = Collections.synchronizedList(new ArrayList<>());

    public static final String CHANNEL_ID_SILENT = "TeleLocSilentChannel";
    public static final String CHANNEL_ID_VOIP = "TeleLocVoipChannel";
    public static final int NOTIFICATION_ID = 9999;

    private volatile boolean m_isRunning = false;

    private PowerManager.WakeLock m_wakeLock = null;
    private WifiManager.MulticastLock m_multicastLock = null;
    private WifiManager.WifiLock m_wifiLock = null;

    private static final int TCP_PORT = 28501;
    private static final int UDP_PORT = 28001;

    private ServerSocket serverSocket;
    private DatagramSocket udpSocket;

    private Thread serverThread;
    private Thread discoveryThread;
    private Thread udpThread;

    private ExecutorService cppSenderExecutor;
    private ConnectivityManager.NetworkCallback wifiCallback;

    private String configPath = "";
    private JSONObject lastCall = null;
    private long lastCallTime = 0;
    private String lastHandledCaller = "";
    public int cnt = 0;
    private WifiP2pManager p2pManager;
    private WifiP2pManager.Channel p2pChannel;

    public synchronized void readJsonConfig() {
        try {
            File file = new File(configPath);
            if (file.exists()) {
                try (FileInputStream fis = new FileInputStream(file)) {
                    byte[] data = new byte[(int) file.length()];
                    int read = fis.read(data);
                    if (read > 0) {
                        configObj = new JSONObject(new String(data, 0, read, StandardCharsets.UTF_8));
                    }
                }
            }
        } catch (Exception e) {
            Log.e(TAG, "Ошибка чтения JSON: " + e.getMessage());
        }
    }

private void excludeUserDups(int ind) {
    synchronized (users) {
        if (ind < 0 || ind >= users.size()) return;
        UserInfo ui = users.get(ind);
        for (int i = 0; i < users.size(); i++) {
            if (i == ind) continue;
            UserInfo u = users.get(i);
            if (u.name.equals(ui.name)
                    || (!u.ip[0].isEmpty() && u.ip[0].equals(ui.ip[0]))
                    || (!u.ip[1].isEmpty() && u.ip[1].equals(ui.ip[1]))
                    || (!u.ip[2].isEmpty() && u.ip[2].equals(ui.ip[2]))) {
                users.remove(i);
                if (i < ind) ind--;
                i--;
            }
        }
    }
}

    public synchronized void saveConfig() {
        try (FileOutputStream fos = new FileOutputStream(configPath)) {
            fos.write(configObj.toString().getBytes(StandardCharsets.UTF_8));
        } catch (Exception e) {
            Log.e(TAG, "saveConfig error: " + e.getMessage());
        }
    }
    public synchronized void readConfig() {
        try {
            readJsonConfig();
            synchronized (users) {
                users.clear();
                JSONArray peerArr = configObj.optJSONArray("peers");
                if (peerArr != null) {
                    for (int i = 0; i < peerArr.length(); i++) {
                        JSONObject peer = peerArr.getJSONObject(i);
                        UserInfo user = new UserInfo();
                        user.name = peer.optString("name");
                        user.lastPing = peer.optLong("lastPing");
                        user.android = peer.optBoolean("android", true);
                        JSONArray ipArr = peer.optJSONArray("ip");
                        if (ipArr != null) {
                            for (int j = 0; j < 3 && j < ipArr.length(); j++) {
                                user.ip[j] = ipArr.optString(j, "");
                            }
                        }
                        users.add(user);
                    }
                }
            }
            lastCall = configObj.optJSONObject("lastCall");
        } catch (Exception e) {
            Log.e(TAG, "readConfig error: " + e.getMessage());
        }
    }

    public void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationManager manager = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
            if (manager != null) {
                NotificationChannel silentChannel = new NotificationChannel(
                        CHANNEL_ID_SILENT, "Дежурный режим рации", NotificationManager.IMPORTANCE_LOW);
                silentChannel.setSound(null, null);
                silentChannel.enableVibration(false);
                manager.createNotificationChannel(silentChannel);

                NotificationChannel voipChannel = new NotificationChannel(
                        CHANNEL_ID_VOIP, "Входящие вызовы TeleLoc", NotificationManager.IMPORTANCE_HIGH);
                voipChannel.enableVibration(true);
                voipChannel.setLockscreenVisibility(Notification.VISIBILITY_PUBLIC);
                manager.createNotificationChannel(voipChannel);
            }
        }
    }

    public Notification createVoipNotification(String text, PendingIntent fullScreenIntent, boolean isRealCall) {
        Notification.Builder builder = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, isRealCall ? CHANNEL_ID_VOIP : CHANNEL_ID_SILENT)
                : new Notification.Builder(this);

        builder.setContentTitle("TeleLoc Рация")
                .setContentText(text)
                .setSmallIcon(android.R.drawable.ic_menu_call);

        if (isRealCall && fullScreenIntent != null) {
            builder.setCategory(Notification.CATEGORY_CALL)
                    .setPriority(Notification.PRIORITY_MAX)
                    .setFullScreenIntent(fullScreenIntent, true)
                    .setAutoCancel(true)
                    .setOngoing(true);
        } else {
            builder.setCategory(Notification.CATEGORY_SERVICE)
                    .setPriority(Notification.PRIORITY_LOW)
                    .setOngoing(true);
        }
        return builder.build();
    }

    private void startInForeground() {
        createNotificationChannel();
        Notification notification = createVoipNotification(
                "Рация TeleLoc работает в дежурном режиме", null, false);

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIFICATION_ID, notification,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_PHONE_CALL
                            | ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
        } else {
            startForeground(NOTIFICATION_ID, notification);
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        instance = this;
        m_isRunning = true;
        cppSenderExecutor = Executors.newSingleThreadExecutor();
        startInForeground();

        try {
            Context deviceProtectedContext = this.createDeviceProtectedStorageContext();
            configPath = deviceProtectedContext.getFilesDir().getAbsolutePath() + "/teleloc.conf";

            bindServiceToWiFi();
            initWifiDirect();

            readConfig();
            createMyUser();

            PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (pm != null) {
                m_wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "TeleLoc::WakeLock");
                m_wakeLock.setReferenceCounted(false);
                m_wakeLock.acquire();
            }

            WifiManager wm = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            if (wm != null) {
                m_multicastLock = wm.createMulticastLock("TeleLoc:MulticastLock");
                m_multicastLock.setReferenceCounted(false);
                m_multicastLock.acquire();

                int wifiMode = Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q
                        ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                        : WifiManager.WIFI_MODE_FULL_HIGH_PERF;
                m_wifiLock = wm.createWifiLock(wifiMode, "TeleLoc:WifiLock");
                m_wifiLock.setReferenceCounted(false);
                m_wifiLock.acquire();
            }
        } catch (Exception e) {
            Log.e(TAG, "Ошибка инициализации ресурсов: " + e.getMessage());
        }

        startSendDiscovery();
        startUdpReceiver();
        serverThread = new Thread(this::listenForCalls, "TeleLoc-TCP-Thread");
        serverThread.start();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        startInForeground();
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        m_isRunning = false;
        Log.w(TAG, "@@@ JAVA onDeastroy");
        try { if (serverSocket != null && !serverSocket.isClosed()) serverSocket.close(); } catch (Exception ignored) {}
        try { if (udpSocket != null && !udpSocket.isClosed()) udpSocket.close(); } catch (Exception ignored) {}
        if (serverThread != null) serverThread.interrupt();
        if (discoveryThread != null) discoveryThread.interrupt();
        if (udpThread != null) udpThread.interrupt();
        if (cppSenderExecutor != null) cppSenderExecutor.shutdownNow();

        if (wifiCallback != null) {
            try {
                ConnectivityManager cm = (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
                if (cm != null) {
                    cm.unregisterNetworkCallback(wifiCallback);
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) cm.bindProcessToNetwork(null);
                }
            } catch (Exception ignored) {}
        }

        try { if (m_wakeLock != null && m_wakeLock.isHeld()) m_wakeLock.release(); } catch (Exception ignored) {}
        try { if (m_wifiLock != null && m_wifiLock.isHeld()) m_wifiLock.release(); } catch (Exception ignored) {}
        try { if (m_multicastLock != null && m_multicastLock.isHeld()) m_multicastLock.release(); } catch (Exception ignored) {}
        instance = null;
        super.onDestroy();
    }
    public void executeCommandFromCpp(int commandId, String param) {
        Log.d(TAG, "@@@ [Java Service] Команда из C++: id=" + commandId + " Парам=" + param);
        switch (commandId) {
            case 0:
                synchronized (users) {
                    if (!users.isEmpty()) {
                        users.get(0).setName(param);
                        excludeUserDups(0);
                    }
                }
                break;
            case 1:
                lastCall = null;
                break;
            case 2:
                Log.w(TAG, "@@@ Java: Cpp TERMINATING");
                break;
            default:
                Log.w(TAG, "@@@ [Java Service] Неизвестный ID команды: " + commandId);
                break;
        }
    }

    private void listenForCalls() {
        while (m_isRunning) {
            try {
                serverSocket = new ServerSocket();
                serverSocket.setReuseAddress(true);
                serverSocket.bind(new InetSocketAddress(TCP_PORT));
                Log.w(TAG, "@@@tcp ServerSocket запущен на порту " + TCP_PORT);

                while (m_isRunning && !serverSocket.isClosed()) {
                    try (Socket clientSocket = serverSocket.accept()) {
                        clientSocket.setSoTimeout(3000);
                        InputStream input = clientSocket.getInputStream();
                        ByteArrayOutputStream baos = new ByteArrayOutputStream();
                        byte[] buffer = new byte[4096];
                        int bytesRead;

                        while ((bytesRead = input.read(buffer)) != -1) {
                            baos.write(buffer, 0, bytesRead);
                            if (input.available() == 0) break;
                        }

                        byte[] finalData = baos.toByteArray();
                        if (finalData.length > 0) {
                            String message = new String(finalData, StandardCharsets.UTF_8);
                            if (message.indexOf("ping") == -1 && message.indexOf("synchronize") == -1)
                                Log.w(TAG, "@@@tcp получено: " + message);
                            handleTcpMessage(message);
                        }
                    } catch (Exception clientEx) {
                        if (m_isRunning) {
                            Log.w(TAG, "@@@tcp ошибка обработки клиента: " + clientEx.getMessage());
                        }
                    }
                }
            } catch (Exception e) {
                if (m_isRunning) {
                    Log.e(TAG, "@@@tcp ServerSocket перезапуск после ошибки: " + e.getMessage());
                    try { Thread.sleep(2000); } catch (InterruptedException ie) { break; }
                }
            } finally {
                try {
                    if (serverSocket != null && !serverSocket.isClosed()) serverSocket.close();
                } catch (Exception ignored) {}
            }
        }
    }
private void handleTcpMessage(String message) {
    try {
        JSONObject obj = new JSONObject(message);
        String type = obj.optString("type");
        if ("incoming_call".equals(type)) {
            saveCall(obj);
            triggerFullScreenCall(message);
            sendToCpp(1, message);
        } else if ("set_name".equals(type)) {
            readConfig();
            String newName = obj.optString("name");
            synchronized (users) {
                if (!users.isEmpty()) users.get(0).setName(newName);
            }
            saveConfig();
        } else if ("synchronize_config".equals(type)) {
            readConfig();
        } else if ("local_tcp_ping".equals(type)) {
            readConfig();
            configObj.put("local_tcp_ping", Instant.now().getEpochSecond());
            saveConfig();
        } else if ("connect_wifi_direct".equals(type)) {
            connectWifiDirect();
        }
    } catch (JSONException jsonEx) {
        Log.e(TAG, "@@@Ошибка парсинга TCP JSON: " + jsonEx.getMessage());
    }
}

private void startSendDiscovery() {
    discoveryThread = new Thread(() -> {
        while (m_isRunning) {
            try {
                cnt++;
                String myName;
                String[] currentIps = new String[3];
                currentIps[0] = getLocalIpAddress(0);
                currentIps[1] = getLocalIpAddress(1);
                currentIps[2] = getLocalIpAddress(2);

                synchronized (users) {
                    if (users.isEmpty()) createMyUser();
                    UserInfo me = users.get(0);
                    myName = me.name;
                    System.arraycopy(currentIps, 0, me.ip, 0, 3);
                }

                JSONObject jDiscovery = new JSONObject();
                jDiscovery.put("type", "discovery");
                jDiscovery.put("name", myName);
                jDiscovery.put("fromservice", true);

                JSONArray ipArr = new JSONArray();
                ipArr.put(currentIps[0]);
                ipArr.put(currentIps[1]);
                ipArr.put(currentIps[2]);
                jDiscovery.put("ip", ipArr);

                byte[] bytes = jDiscovery.toString().getBytes(StandardCharsets.UTF_8);

                List<String> targetIps = new ArrayList<>();
                if (!currentIps[0].isEmpty()) {
                    targetIps.add("255.255.255.255");
                }
                if (!currentIps[1].isEmpty()) {
                    String bcast = getBroadcastForIp(currentIps[1]);
                    if (!bcast.isEmpty()) {
                        targetIps.add(bcast);
                    }
                }

                if (!targetIps.isEmpty()) {
                    try (DatagramSocket socket = new DatagramSocket()) {
                        socket.setBroadcast(true);
                        for (String ip : targetIps) {
                            try {
                                DatagramPacket packet = new DatagramPacket(
                                        bytes, bytes.length, InetAddress.getByName(ip), UDP_PORT);
                                socket.send(packet);
                            } catch (Exception ignored) {}
                        }
                    }
                }

                if (m_isRunning) {
                    sendToCpp(0, usersToString());
                }
            } catch (Exception e) {
                if (m_isRunning) {
                    Log.w(TAG, "Ошибка Discovery пакета: " + e.getMessage());
                }
            } finally {
                if (m_isRunning) {
                    try {
                        Thread.sleep(10000);
                    } catch (InterruptedException ie) {
                        break;
                    }
                }
            }
        }
    }, "TeleLoc-Discovery-Thread");
    discoveryThread.start();
}
private void startUdpReceiver() {
        udpThread = new Thread(() -> {
            byte[] buffer = new byte[4096];
            while (m_isRunning) {
                try {
                    udpSocket = new DatagramSocket(null);
                    udpSocket.setReuseAddress(true);
                    udpSocket.bind(new InetSocketAddress(UDP_PORT));
                    Log.w(TAG, "@@@udp приемник запущен на порту " + UDP_PORT);

                    while (m_isRunning && !udpSocket.isClosed()) {
                        DatagramPacket packet = new DatagramPacket(buffer, buffer.length);
                        udpSocket.receive(packet);
                        String message = new String(
                                packet.getData(), 0, packet.getLength(), StandardCharsets.UTF_8).trim();
                        try {
                            JSONObject obj = new JSONObject(message);
                            String stype = obj.optString("type");
                            String pName = obj.optString("name");
                            String pIp = obj.optString("ip");
                            boolean android = obj.optInt("android") == 1 || obj.optBoolean("android", false);

                            if ("discovery".equals(stype)) {
                                if (!pName.isEmpty() && !pIp.isEmpty()) {
                                    updatePeer(pName, pIp, android);
                                }
                            } else if ("incoming_call".equals(stype) || "incoming_call1".equals(stype)) {
                                long now = System.currentTimeMillis();
                                if (!pName.equals(lastHandledCaller) || (now - lastCallTime) > 2000) {
                                    lastHandledCaller = pName;
                                    saveCall(obj);
                                    triggerFullScreenCall(message);
                                    sendToCpp(1, message);
                                }
                            }                        } catch (Exception parseEx) {
                            Log.e(TAG, "Ошибка UDP JSON: " + parseEx.getMessage());
                        }
                    }
                } catch (Exception e) {
                    if (m_isRunning) {
                        Log.e(TAG, "Перезапуск UDP приемника после ошибки: " + e.getMessage());
                        try { Thread.sleep(2000); } catch (InterruptedException ie) { break; }
                    }
                } finally {
                    try {
                        if (udpSocket != null && !udpSocket.isClosed()) udpSocket.close();
                    } catch (Exception ignored) {}
                }
            }
        }, "TeleLoc-UDP-Thread");
        udpThread.start();
    }

public void triggerFullScreenCall(String callStr) {
    Log.d(TAG, "@@@ [Java Service] Вызов triggerFullScreenCall(): " + callStr);

    PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
    if (pm != null) {
        @SuppressWarnings("deprecation")
        PowerManager.WakeLock wl = pm.newWakeLock(
                PowerManager.FULL_WAKE_LOCK
                        | PowerManager.ACQUIRE_CAUSES_WAKEUP
                        | PowerManager.ON_AFTER_RELEASE,
                "TeleLoc:CallWakeLock"
        );
        wl.acquire(10000);
    }

    // 1. Выводим основной процесс (где живет TeleLocActivity) из заморозки ядра
    Intent unfreezeIntent = new Intent(getPackageName() + ".UNFREEZE");
    unfreezeIntent.setPackage(getPackageName());
    sendBroadcast(unfreezeIntent);

    // 2. Через 150 мс поднимаем TeleLocActivity
    new Handler(Looper.getMainLooper()).postDelayed(() -> {
        Intent callIntent = new Intent(this, TeleLocActivity.class);
        callIntent.setAction(getPackageName() + ".WAKE_UP_ACTION");
        callIntent.putExtra("callerName", callStr);
        callIntent.putExtra("remoteIp", "0.0.0.0");
        callIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                | Intent.FLAG_ACTIVITY_CLEAR_TOP
                | Intent.FLAG_ACTIVITY_SINGLE_TOP);

        NotificationManager manager = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (manager != null) {
            int requestCode = (int) (System.currentTimeMillis() & 0xfffffff);
            int pendingFlags = PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE;
            PendingIntent fullScreenPendingIntent = PendingIntent.getActivity(this, requestCode, callIntent, pendingFlags);

            Notification.Builder builder = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                    ? new Notification.Builder(this, CHANNEL_ID_VOIP)
                    : new Notification.Builder(this);

            Notification.Action answerAction = new Notification.Action.Builder(
                    android.R.drawable.ic_menu_call, "Ответить", fullScreenPendingIntent).build();

            builder.setSmallIcon(android.R.drawable.ic_menu_call)
                    .setContentTitle("Входящий вызов")
                    .setContentText("Вызывает: " + callStr)
                    .setContentIntent(fullScreenPendingIntent)
                    .addAction(answerAction)
                    .setAutoCancel(true)
                    .setOngoing(true)
                    .setCategory(Notification.CATEGORY_CALL)
                    .setPriority(Notification.PRIORITY_MAX)
                    .setVisibility(Notification.VISIBILITY_PUBLIC)
                    .setFullScreenIntent(fullScreenPendingIntent, true);

            manager.notify(102, builder.build());

            new Handler(Looper.getMainLooper()).postDelayed(() -> {
                try { manager.cancel(102); } catch (Exception ignored) {}
            }, 15000);
        }

        try {
            startActivity(callIntent);
        } catch (Exception e) {
            Log.w(TAG, "Background startActivity заблокирован ОС (работает FullScreenIntent)");
        }
    }, 150);
}

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        Log.d(TAG, "@@@ [Java Service] onTaskRemoved — планируем перезапуск ForegroundService");
        Intent restartServiceIntent = new Intent(getApplicationContext(), this.getClass());
        restartServiceIntent.setPackage(getPackageName());

        int flags = Build.VERSION.SDK_INT >= Build.VERSION_CODES.M
                ? PendingIntent.FLAG_ONE_SHOT | PendingIntent.FLAG_IMMUTABLE
                : PendingIntent.FLAG_ONE_SHOT;

        PendingIntent restartServicePendingIntent = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? PendingIntent.getForegroundService(getApplicationContext(), 1, restartServiceIntent, flags)
                : PendingIntent.getService(getApplicationContext(), 1, restartServiceIntent, flags);

        AlarmManager alarmManager = (AlarmManager) getApplicationContext().getSystemService(Context.ALARM_SERVICE);
        if (alarmManager != null) {
            alarmManager.set(AlarmManager.RTC_WAKEUP, System.currentTimeMillis() + 1000, restartServicePendingIntent);
        }
        super.onTaskRemoved(rootIntent);
    }

    private void updatePeer(String name, String sip, boolean android) {
        try {
            synchronized (users) {
                if (users.isEmpty()) readConfig();
                if (users.isEmpty()) createMyUser();

                String[] ip = new String[3];
                JSONArray ipArr = new JSONArray(sip);
                for (int i = 0; i < 3; i++) ip[i] = ipArr.optString(i, "");

                if (name.equals(users.get(0).name)) {
                    UserInfo user0 = users.get(0);
                    System.arraycopy(ip, 0, user0.ip, 0, 3);
                    user0.lastPing = System.currentTimeMillis();
                    user0.android = true;
                    saveUsers();
                    return;
                }

                int ind = -1;
                for (int i = 0; i < users.size(); i++) {
                    UserInfo user = users.get(i);
                    if (user.name.equals(name)) {
                        ind = i;
                        System.arraycopy(ip, 0, user.ip, 0, 3);
                        user.lastPing = System.currentTimeMillis();
                        user.android = android;
                        break;
                    }
                }
                if (ind == -1) {
                    UserInfo u = new UserInfo();
                    u.name = name;
                    System.arraycopy(ip, 0, u.ip, 0, 3);
                    u.lastPing = System.currentTimeMillis();
                    u.android = android;
                    users.add(u);
                    ind = users.size() - 1;
                }
                excludeUserDups(ind);
            }
            saveUsers();
        } catch (Exception e) {
            Log.e(TAG, "Ошибка updatePeer: " + e.getMessage());
        }
    }

    private void bindServiceToWiFi() {
        final ConnectivityManager connectivityManager =
                (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
        if (connectivityManager == null) return;

        NetworkRequest request = new NetworkRequest.Builder()
                .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .build();

        wifiCallback = new ConnectivityManager.NetworkCallback() {
            @Override
            public void onAvailable(Network network) {
                super.onAvailable(network);
                try {
                    if (serverSocket != null && !serverSocket.isClosed()) {
                        serverSocket.close();
                    }

                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                        connectivityManager.bindProcessToNetwork(network);
                    }
                } catch (Exception e) {
                    Log.e(TAG, "Ошибка Wi-Fi привязки: " + e.getMessage());
                }
            }

            @Override
            public void onLost(Network network) {
                super.onLost(network);
                try {
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                        connectivityManager.bindProcessToNetwork(null);
                    }
                } catch (Exception ignored) {}
            }
        };
        connectivityManager.requestNetwork(request, wifiCallback);
    }

private String getLocalIpAddress(int netType) {
    try {
        List<NetworkInterface> interfaces = Collections.list(NetworkInterface.getNetworkInterfaces());
        for (NetworkInterface intf : interfaces) {
            String ifName = intf.getName();
            if (ifName == null) continue;

            // Отсекаем мобильный интернет (rmnet/ccmni), оставляем только Wi-Fi, Hotspot и P2P
            boolean isWifiLike = ifName.startsWith("wlan") || ifName.startsWith("ap")
                    || ifName.startsWith("swlan") || ifName.startsWith("p2p");
            if (!isWifiLike) continue;

            boolean isApInterface = ifName.startsWith("ap") || ifName.startsWith("swlan");

            for (InterfaceAddress ifAddr : intf.getInterfaceAddresses()) {
                InetAddress addr = ifAddr.getAddress();
                if (addr == null || addr.isLoopbackAddress()) continue;
                String sAddr = addr.getHostAddress();
                if (sAddr == null || sAddr.contains(":")) continue; // Только IPv4
                //Log.d(TAG, "@@@ JAVA sAddr=" + ifName + "  " +sAddr);

                if (sAddr.startsWith("192.168.49.")) {
                    if (netType == 2) return sAddr;
                } else if (isApInterface || sAddr.startsWith("10.")) {
                    if (netType == 1) return sAddr;
                } else if (sAddr.startsWith("192.168.")) {
                    if (netType == 0) return sAddr;
                }
            }
        }
    } catch (Exception e) {
        Log.e(TAG, "getLocalIpAddress error: " + e.getMessage());
    }
    return "";
}
private String getBroadcastForIp(String localIp) {
    if (localIp == null || localIp.isEmpty()) return "";
    try {
        for (NetworkInterface intf : Collections.list(NetworkInterface.getNetworkInterfaces())) {
            for (InterfaceAddress ifAddr : intf.getInterfaceAddresses()) {
                if (ifAddr.getAddress() != null
                        && localIp.equals(ifAddr.getAddress().getHostAddress())
                        && ifAddr.getBroadcast() != null) {
                    return ifAddr.getBroadcast().getHostAddress();
                }
            }
        }
    } catch (Exception ignored) {}
    return "";
}

    private String usersToString() {
        try {
            JSONObject obj = new JSONObject();
            obj.put("peers", usersToJson());
            return obj.toString();
        } catch (Exception e) {
            return "";
        }
    }

    private void saveUsers() {
        try {
            configObj.put("peers", usersToJson());
            saveConfig();
        } catch (Exception ignored) {}
    }

    public void saveCall(JSONObject obj) {
        try {
            lastCall = obj;
            lastCallTime = System.currentTimeMillis();
            lastCall.put("time", lastCallTime);
            configObj.put("lastCall", lastCall);
            saveConfig();
        } catch (Exception ignored) {}
    }

    private JSONArray usersToJson() {
        JSONArray peers = new JSONArray();
        try {
            synchronized (users) {
                for (UserInfo u : users) {
                    JSONObject peer = new JSONObject();
                    peer.put("name", u.name);
                    peer.put("lastPing", u.lastPing);
                    peer.put("android", u.android);
                    JSONArray ipArr = new JSONArray();
                    for (int j = 0; j < 3; j++) ipArr.put(u.ip[j]);
                    peer.put("ip", ipArr);
                    peers.put(peer);
                }
            }
        } catch (Exception ignored) {}
        return peers;
    }

    private void createMyUser() {
        synchronized (users) {
            if (!users.isEmpty()) return;
            UserInfo u = new UserInfo();
            u.name = "Malamu";
            u.android = true;
            for (int i = 0; i < 3; i++) u.ip[i] = getLocalIpAddress(i);
            users.add(u);
        }
    }

    void sendToCpp(int num, String message) {
        if (cppSenderExecutor == null || cppSenderExecutor.isShutdown()) return;
        cppSenderExecutor.execute(() -> {
            try {
                JSONObject obj = new JSONObject();
                switch (num) {
                    case 0:
                        obj.put("type", "peers");
                        obj.put("data", message);
                        synchronized (users) {
                            obj.put("name", users.isEmpty() ? "" : users.get(0).name);
                        }
                        break;
                    case 1:
                        obj = new JSONObject(message);
                        break;
                }
                String payload = obj.toString() + "\n";

                try (Socket socket = new Socket()) {
                    socket.connect(new InetSocketAddress("127.0.0.1", 28000), 300);
                    OutputStream out = socket.getOutputStream();
                    out.write(payload.getBytes(StandardCharsets.UTF_8));
                    out.flush();
                }
            } catch (Exception ignored) {}
        });
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
private void initWifiDirect() {
    p2pManager = (WifiP2pManager) getSystemService(Context.WIFI_P2P_SERVICE);
    if (p2pManager != null) {
        p2pChannel = p2pManager.initialize(this, getMainLooper(), null);
    }
}

public void connectWifiDirect() {
    if (p2pManager == null || p2pChannel == null) {
        initWifiDirect();
    }
    if (p2pManager == null || p2pChannel == null) return;

    try {
        // 1. Запускаем поиск устройств Wi-Fi Direct
        p2pManager.discoverPeers(p2pChannel, new WifiP2pManager.ActionListener() {
            @Override
            public void onSuccess() {
                Log.d(TAG, "@@@ [Wi-Fi Direct] Поиск пиров запущен...");
                // 2. Через 2 секунды запрашиваем список найденных устройств и подключаемся к первому
                new Handler(Looper.getMainLooper()).postDelayed(() -> requestAndConnectFirstPeer(), 2000);
            }

            @Override
            public void onFailure(int reason) {
                Log.w(TAG, "@@@ [Wi-Fi Direct] Не удалось запустить поиск (код " + reason + ")");
            }
        });
    } catch (SecurityException se) {
        Log.e(TAG, "@@@ [Wi-Fi Direct] Нет разрешений (Location / Nearby Wi-Fi): " + se.getMessage());
    }
}

private void requestAndConnectFirstPeer() {
    if (p2pManager == null || p2pChannel == null) return;
    try {
        p2pManager.requestPeers(p2pChannel, new WifiP2pManager.PeerListListener() {
            @Override
            public void onPeersAvailable(WifiP2pDeviceList peersList) {
                if (peersList == null || peersList.getDeviceList().isEmpty()) {
                    Log.w(TAG, "@@@ [Wi-Fi Direct] Устройства рядом не найдены");
                    return;
                }
                // Берём первое доступное устройство из списка
                WifiP2pDevice targetDevice = peersList.getDeviceList().iterator().next();
                WifiP2pConfig config = new WifiP2pConfig();
                config.deviceAddress = targetDevice.deviceAddress;
                config.wps.setup = WpsInfo.PBC; // Подключение по кнопке без PIN-кода

                p2pManager.connect(p2pChannel, config, new WifiP2pManager.ActionListener() {
                    @Override
                    public void onSuccess() {
                        Log.d(TAG, "@@@ [Wi-Fi Direct] Запрос на подключение отправлен к: " + targetDevice.deviceName);
                    }

                    @Override
                    public void onFailure(int reason) {
                        Log.w(TAG, "@@@ [Wi-Fi Direct] Ошибка подключения (код " + reason + ")");
                    }
                });
            }
        });
    } catch (SecurityException se) {
        Log.e(TAG, "@@@ [Wi-Fi Direct] Нет разрешений: " + se.getMessage());
    }
}

public void startWifiDirectDiscovery() {
    if (p2pManager == null || p2pChannel == null) return;
    try {
        p2pManager.discoverPeers(p2pChannel, new WifiP2pManager.ActionListener() {
            @Override
            public void onSuccess() {
                Log.d(TAG, "@@@ [Wi-Fi Direct] Поиск устройств запущен");
            }
            @Override
            public void onFailure(int reason) {
                Log.w(TAG, "@@@ [Wi-Fi Direct] Ошибка поиска: " + reason);
            }
        });
    } catch (SecurityException se) {
        Log.e(TAG, "@@@ [Wi-Fi Direct] Нет разрешений: " + se.getMessage());
    }
}

public void createWifiDirectGroup() {
    if (p2pManager == null || p2pChannel == null) return;
    try {
        // Создаём автономную P2P-группу: этот телефон станет точкой доступа с IP 192.168.49.1
        p2pManager.createGroup(p2pChannel, new WifiP2pManager.ActionListener() {
            @Override
            public void onSuccess() {
                Log.d(TAG, "@@@ [Wi-Fi Direct] Группа создана (мой IP 192.168.49.1)");
            }
            @Override
            public void onFailure(int reason) {
                Log.w(TAG, "@@@ [Wi-Fi Direct] Ошибка создания группы: " + reason);
            }
        });
    } catch (SecurityException se) {
        Log.e(TAG, "@@@ [Wi-Fi Direct] Нет разрешений: " + se.getMessage());
    }
}
}
