package com.panel.daphile;

import android.annotation.SuppressLint;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.BluetoothStatusCodes;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import java.util.UUID;
import java.util.function.Consumer;

@SuppressLint("MissingPermission")
final class BleLink {
    static final UUID SERVICE = UUID.fromString("a0970e32-c393-4984-8cb8-76783a190000");
    private static final UUID CONTROL = UUID.fromString("a0970e32-c393-4984-8cb8-76783a190001");

    private final Context context;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Consumer<String> disconnected;
    private final Runnable ready;
    private BluetoothGatt gatt;
    private BluetoothGattCharacteristic control;
    private boolean announced;
    private boolean registered;
    private Consumer<byte[]> pending;
    private byte[] command;
    private long authDeadline;
    private final Runnable timeout = () -> fail("蓝牙通信超时，请重新连接");

    BleLink(Context context, Runnable ready, Consumer<String> disconnected) {
        this.context = context;
        this.ready = ready;
        this.disconnected = disconnected;
        IntentFilter filter = new IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED);
        if (Build.VERSION.SDK_INT >= 33) context.registerReceiver(bondReceiver, filter, Context.RECEIVER_EXPORTED);
        else context.registerReceiver(bondReceiver, filter);
        registered = true;
    }

    void connect(BluetoothDevice device) {
        close();
        try {
            gatt = device.connectGatt(context, false, callback, BluetoothDevice.TRANSPORT_LE);
            if (gatt == null) fail("无法连接面板");
            else main.postDelayed(timeout, 65000);
        } catch (SecurityException e) {
            fail("请允许附近设备权限");
        }
    }

    boolean ready() {
        return announced;
    }

    boolean busy() {
        return pending != null;
    }

    void dispose() {
        close();
        if (registered) {
            context.unregisterReceiver(bondReceiver);
            registered = false;
        }
    }

    void close() {
        main.removeCallbacksAndMessages(null);
        if (gatt != null) {
            try {
                gatt.disconnect();
                gatt.close();
            } catch (SecurityException ignored) {
                // Permission can be revoked while connected.
            }
        }
        gatt = null;
        control = null;
        announced = false;
        pending = null;
        command = null;
    }

    boolean request(byte[] data, Consumer<byte[]> result) {
        if (!ready() || busy()) return false;
        pending = result;
        command = data;
        authDeadline = android.os.SystemClock.elapsedRealtime() + 65000;
        main.postDelayed(timeout, 68000);
        write();
        return true;
    }

    private final BroadcastReceiver bondReceiver = new BroadcastReceiver() {
        @Override public void onReceive(Context ctx, Intent intent) {
            BluetoothDevice device = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
            if (gatt == null || !gatt.getDevice().equals(device)) return;
            int state = intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.ERROR);
            if (state == BluetoothDevice.BOND_BONDED) {
                main.postDelayed(BleLink.this::announceIfBonded, 400);
            } else if (state == BluetoothDevice.BOND_NONE &&
                       intent.getIntExtra(BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, BluetoothDevice.ERROR) ==
                       BluetoothDevice.BOND_BONDING) {
                fail("配对没有完成，请在面板重新开启蓝牙");
            }
        }
    };

    private void announceIfBonded() {
        if (gatt == null || control == null || announced ||
            gatt.getDevice().getBondState() != BluetoothDevice.BOND_BONDED) return;
        announced = true;
        main.removeCallbacks(timeout);
        ready.run();
    }

    private void write() {
        if (gatt == null || command == null) return;
        boolean started;
        try {
            if (Build.VERSION.SDK_INT >= 33) {
                started = gatt.writeCharacteristic(control, command,
                    BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) == BluetoothStatusCodes.SUCCESS;
            } else {
                control.setWriteType(BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT);
                control.setValue(command);
                started = gatt.writeCharacteristic(control);
            }
        } catch (SecurityException e) {
            started = false;
        }
        if (!started) fail("无法向面板发送指令");
    }

    private void fail(String reason) {
        close();
        disconnected.accept(reason);
    }

    private final BluetoothGattCallback callback = new BluetoothGattCallback() {
        @Override public void onConnectionStateChange(BluetoothGatt source, int status, int state) {
            main.post(() -> {
                if (source != gatt) return;
                if (status != BluetoothGatt.GATT_SUCCESS || state == BluetoothProfile.STATE_DISCONNECTED) {
                    fail("蓝牙已断开，可在面板菜单重新开启");
                } else if (state == BluetoothProfile.STATE_CONNECTED && !source.discoverServices()) {
                    fail("无法读取面板的蓝牙服务");
                }
            });
        }

        @Override public void onServicesDiscovered(BluetoothGatt source, int status) {
            main.post(() -> {
                if (source != gatt) return;
                BluetoothGattService service = source.getService(SERVICE);
                control = service == null ? null : service.getCharacteristic(CONTROL);
                if (status != BluetoothGatt.GATT_SUCCESS || control == null) {
                    fail("面板未提供 Daphile 控制服务");
                    return;
                }
                BluetoothDevice device = source.getDevice();
                if (device.getBondState() == BluetoothDevice.BOND_NONE) device.createBond();
                main.postDelayed(BleLink.this::announceIfBonded, 400);
            });
        }

        @Override public void onCharacteristicWrite(BluetoothGatt source, BluetoothGattCharacteristic c, int status) {
            main.post(() -> {
                if (source != gatt || pending == null || !CONTROL.equals(c.getUuid())) return;
                if ((status == 5 || status == 15) && android.os.SystemClock.elapsedRealtime() < authDeadline) {
                    main.postDelayed(BleLink.this::write, 500);
                    return;
                }
                if (status != BluetoothGatt.GATT_SUCCESS || !source.readCharacteristic(control)) {
                    fail("蓝牙配对或读取失败，请重新连接");
                }
            });
        }

        @Override public void onCharacteristicRead(BluetoothGatt source, BluetoothGattCharacteristic c, int status) {
            if (Build.VERSION.SDK_INT < 33) {
                byte[] value = c.getValue();
                receive(source, c, value == null ? new byte[0] : value.clone(), status);
            }
        }

        @Override public void onCharacteristicRead(BluetoothGatt source, BluetoothGattCharacteristic c,
                                                     byte[] value, int status) {
            receive(source, c, value, status);
        }
    };

    private void receive(BluetoothGatt source, BluetoothGattCharacteristic c, byte[] value, int status) {
        main.post(() -> {
            if (source != gatt || pending == null || !CONTROL.equals(c.getUuid())) return;
            if (status != BluetoothGatt.GATT_SUCCESS || value.length == 0) {
                fail("面板未返回有效数据");
                return;
            }
            Consumer<byte[]> result = pending;
            pending = null;
            command = null;
            main.removeCallbacks(timeout);
            result.accept(value);
        });
    }
}
