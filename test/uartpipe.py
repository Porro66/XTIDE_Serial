import socket, serial, threading, time

ser = serial.Serial('/dev/ttyS0', 115200, timeout=0.05)
sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
sock.connect('/tmp/vbox_com1')

def host_to_vm():
    while True:
        data = ser.read(514)
        if data:
            sock.sendall(data)

threading.Thread(target=host_to_vm, daemon=True).start()

while True:
    data = sock.recv(64)
    if not data:
        break
    ser.write(data)
    ser.flush()
    time.sleep(0.006)
