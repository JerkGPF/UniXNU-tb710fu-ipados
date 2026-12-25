#!/usr/bin/env python3
"""Continuous CDC 1209:0001 logger for user110 verification, with a simple command queue."""
import json, os, pathlib, time
import os
import serial
from serial.tools import list_ports
ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))

LOG = (ROOT / 'log/user110_cdc_live.log')
TLOG = (ROOT / 'log/user110_cdc_time.log')
CMD = (ROOT / 'log/user110_cdc_cmd.json')
STOP = (ROOT / 'log/stop_cdc_live110')


def find_port():
    for p in list_ports.comports():
        if (p.vid, p.pid) == (0x1209, 0x0001):
            return p.device
    return None


def logline(text):
    with TLOG.open('a') as f:
        f.write(time.strftime('%F %T ') + text + '\n')


def main():
    for p in (CMD, STOP):
        p.unlink(missing_ok=True)
    logline('logger start')
    while not STOP.exists():
        port = find_port()
        if not port:
            time.sleep(0.5)
            continue
        try:
            s = serial.Serial(port, 115200, timeout=0.1)
        except Exception as e:
            logline(f'open {port} failed: {e}')
            time.sleep(0.5)
            continue
        s.dtr = True
        s.rts = True
        logline(f'connected {port}')
        with LOG.open('ab') as lf:
            lf.write(f'\n===== CDC connect {time.strftime("%F %T")} {port} =====\n'.encode())
            lf.flush()
            last_io = time.time()
            while not STOP.exists():
                # command queue
                if CMD.exists():
                    try:
                        req = json.loads(CMD.read_text())
                        CMD.unlink(missing_ok=True)
                    except Exception:
                        req = None
                        CMD.unlink(missing_ok=True)
                    if req and req.get('cmd'):
                        cmd = str(req['cmd'])
                        timeout = float(req.get('timeout', 3.0))
                        rid = req.get('id', 'last')
                        lf.write(f'\n>>> CMD {time.strftime("%H:%M:%S")} {cmd}\n'.encode())
                        lf.flush()
                        logline(f'CMD {cmd}')
                        try:
                            s.write((cmd + '\n').encode())
                            s.flush()
                        except Exception as e:
                            logline(f'write failed: {e}')
                            break
                        resp = bytearray()
                        end = time.time() + timeout
                        last = time.time()
                        read_error = None
                        while time.time() < end:
                            try:
                                chunk = s.read(4096)
                            except Exception as e:
                                read_error = e
                                break
                            if chunk:
                                resp += chunk
                                lf.write(chunk)
                                lf.flush()
                                last = time.time()
                            elif resp and time.time() - last > 0.4:
                                break
                        (ROOT / 'log' / f'user110_cdc_resp_{rid}.txt').write_bytes(bytes(resp))
                        lf.write(f'\n<<< CMD END {rid} {len(resp)}B\n'.encode())
                        lf.flush()
                        if read_error is not None:
                            logline(f'read failed: {read_error}')
                            break
                        last_io = time.time()
                        continue
                try:
                    chunk = s.read(4096)
                except Exception as e:
                    logline(f'read failed: {e}')
                    break
                if chunk:
                    now=time.time()
                    lf.write(('\n[' + time.strftime('%H:%M:%S', time.localtime(now)) + ('.%03d' % int((now % 1) * 1000)) + '] ').encode())
                    lf.write(chunk)
                    lf.flush()
                    last_io = now
                elif time.time() - last_io > 30:
                    logline('idle 30s')
                    last_io = time.time()
        logline(f'disconnected {port}')
        try:
            s.close()
        except Exception:
            pass
        time.sleep(0.3)
    logline('logger stop')


if __name__ == '__main__':
    main()
