import serial, time, sys, os

port_name = sys.argv[1] if len(sys.argv) > 1 else "COM6"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 25.0
out_path = sys.argv[3] if len(sys.argv) > 3 else "capture.log"

def open_port():
    s = serial.Serial(port_name, 115200, timeout=0.2)
    s.setDTR(False)
    s.setRTS(False)
    return s

ser = open_port()
time.sleep(0.2)
try:
    ser.reset_input_buffer()
except Exception:
    pass

# Hard reset: pulse EN (RTS) low, keep IO0 (DTR) deasserted.
ser.setRTS(True)
ser.setDTR(False)
time.sleep(0.2)
ser.setRTS(False)
ser.setDTR(False)
time.sleep(0.05)

start = time.time()
data = bytearray()
reopens = 0
with open(out_path, "wb") as f:
    while time.time() - start < seconds:
        try:
            n = ser.in_waiting
            chunk = ser.read(n) if n else ser.read(1)
            if chunk:
                if chunk == b"\x00":
                    continue
                data.extend(chunk)
                f.write(chunk)
                f.flush()
        except serial.SerialException:
            reopens += 1
            try:
                ser.close()
            except Exception:
                pass
            time.sleep(0.3)
            try:
                ser = open_port()
                time.sleep(0.2)
            except Exception:
                time.sleep(0.3)
try:
    ser.close()
except Exception:
    pass

text = data.decode("utf-8", errors="replace")
print(f"CAPTURE_BYTES={len(data)} REOPENS={reopens}")
print(text[-12000:])
