"""미니 아케이드 게임기 UART 프로토콜 (STX | CMD | LEN | DATA | ETX)"""
import threading
import time

import serial

BAUD = 115200
STX, ETX = 0x02, 0x03
MAX_LEN = 16

# PC -> UNO
CMD_PING = 0x01
CMD_STATUS = 0x02
CMD_START = 0x10
CMD_STOP = 0x11
CMD_LEVEL = 0x12
CMD_GAMETIME = 0x13
CMD_FAN = 0x14
CMD_BRIGHT = 0x15
CMD_POWER = 0x16
CMD_HOLD = 0x17

# UNO -> PC
RSP_ACK = 0x80
RSP_NAK = 0x81
RSP_SENSOR = 0xA0
RSP_STATUS = 0xB0
EVT_HIT = 0x90
EVT_GAME = 0x91
EVT_STATE = 0x92
EVT_TICK = 0x93
EVT_MENU = 0x94

CMD_NAMES = {
    CMD_PING: "PING", CMD_STATUS: "GET_STATUS", CMD_START: "START", CMD_STOP: "STOP",
    CMD_LEVEL: "SET_LEVEL", CMD_GAMETIME: "SET_GAMETIME", CMD_FAN: "SET_FAN",
    CMD_BRIGHT: "SET_BRIGHT", CMD_POWER: "SET_POWER", CMD_HOLD: "SET_HOLD",
    RSP_ACK: "ACK", RSP_NAK: "NAK", RSP_SENSOR: "SENSOR", RSP_STATUS: "STATUS",
    EVT_HIT: "EVT_HIT", EVT_GAME: "EVT_GAME", EVT_STATE: "EVT_STATE",
    EVT_TICK: "EVT_TICK", EVT_MENU: "EVT_MENU",
}
STATE_NAMES = {0: "절전", 1: "메뉴", 2: "카운트다운", 3: "게임 중", 4: "결과"}
MODE_NAMES = {1: "타이밍 스톱", 2: "두더지 잡기"}
ERR_NAMES = {1: "길이 오류", 2: "값 범위 오류", 3: "지금 상태에서는 불가", 4: "없는 명령"}

MODE_TIMING = 1
MODE_WHACK = 2


def build_packet(cmd, data=b""):
    data = bytes(data)
    if len(data) > MAX_LEN:
        raise ValueError("DATA는 16바이트 이하")
    return bytes([STX, cmd, len(data)]) + data + bytes([ETX])


class PacketParser:
    """펌웨어와 같은 상태기계: STX 대기 -> CMD -> LEN -> DATA -> ETX"""

    def __init__(self):
        self.reset()
        self.last = 0.0

    def reset(self):
        self.state = 0
        self.cmd = 0
        self.len = 0
        self.buf = bytearray()

    def feed(self, data, now=None):
        now = time.monotonic() if now is None else now
        packets = []
        if self.state != 0 and now - self.last > 0.1:
            self.reset()
        for b in data:
            self.last = now
            if self.state == 0:
                if b == STX:
                    self.state = 1
            elif self.state == 1:
                self.cmd = b
                self.state = 2
            elif self.state == 2:
                if b > MAX_LEN:
                    self.reset()
                else:
                    self.len = b
                    self.buf = bytearray()
                    self.state = 3 if b else 4
            elif self.state == 3:
                self.buf.append(b)
                if len(self.buf) >= self.len:
                    self.state = 4
            elif self.state == 4:
                if b == ETX:
                    packets.append((self.cmd, bytes(self.buf)))
                self.reset()
        return packets


def _u16(d, i):
    return (d[i] << 8) | d[i + 1]


def _s16(d, i):
    v = _u16(d, i)
    return v - 0x10000 if v >= 0x8000 else v


_LENGTHS = {RSP_ACK: 1, RSP_NAK: 2, RSP_STATUS: 12, RSP_SENSOR: 10, EVT_HIT: 4,
            EVT_GAME: 6, EVT_STATE: 1, EVT_TICK: 1, EVT_MENU: 3}


def decode(cmd, d):
    """수신 패킷을 dict로 바꾼다. 길이가 명세와 다르면 None"""
    if cmd not in _LENGTHS or len(d) != _LENGTHS[cmd]:
        return None
    if cmd == RSP_ACK:
        return {"type": "ack", "cmd": d[0]}
    if cmd == RSP_NAK:
        return {"type": "nak", "cmd": d[0], "err": d[1]}
    if cmd == RSP_STATUS:
        return {"type": "status", "state": d[0], "mode": d[1], "level": d[2], "score": _u16(d, 3),
                "info": d[5], "game_time": d[6], "power": d[7], "bright_manual": d[8],
                "bright": d[9], "fan_manual": d[10], "fan": d[11]}
    if cmd == RSP_SENSOR:
        t = _s16(d, 0)
        h = _u16(d, 2)
        dist = _u16(d, 6)
        return {"type": "sensor",
                "temp": None if t == 0x7FFF else t / 10,
                "hum": None if h == 0xFFFF else h / 10,
                "light": _u16(d, 4),
                "dist": None if dist == 0xFFFF else dist,
                "fan": d[8], "bright": d[9]}
    if cmd == EVT_HIT:
        return {"type": "hit", "result": d[0], "button": d[1], "score": _u16(d, 2)}
    if cmd == EVT_GAME:
        return {"type": "game", "kind": d[0], "mode": d[1], "level": d[2],
                "score": _u16(d, 3), "new_best": bool(d[5])}
    if cmd == EVT_STATE:
        return {"type": "state", "state": d[0]}
    if cmd == EVT_TICK:
        return {"type": "tick", "value": d[0]}
    if cmd == EVT_MENU:
        return {"type": "menu", "mode": d[0], "level": d[1], "game_time": d[2]}
    return None


def hexstr(cmd, data):
    return " ".join(f"{b:02X}" for b in build_packet(cmd, data))


class SerialLink:
    """백그라운드 스레드에서 수신하고 결과를 queue에 넣는다.
    queue 항목: ("rx", cmd, data) / ("tx", cmd, data) / ("error", 메시지)"""

    def __init__(self, inbox):
        self.inbox = inbox
        self.ser = None
        self.thread = None
        self.running = False
        self.lock = threading.Lock()

    @property
    def connected(self):
        return self.ser is not None and self.running

    def open(self, port):
        self.ser = serial.serial_for_url(port, BAUD, timeout=0.05)
        self.parser = PacketParser()
        self.running = True
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()

    def close(self):
        self.running = False
        if self.thread is not None:
            self.thread.join(timeout=0.5)
        if self.ser is not None:
            try:
                self.ser.close()
            except Exception:
                pass
        self.ser = None

    def send(self, cmd, data=b""):
        if not self.connected:
            return False
        pkt = build_packet(cmd, data)
        try:
            with self.lock:
                self.ser.write(pkt)
        except (serial.SerialException, OSError) as e:
            self.inbox.put(("error", str(e)))
            return False
        self.inbox.put(("tx", cmd, bytes(data)))
        return True

    def _reader(self):
        while self.running:
            try:
                data = self.ser.read(64)
            except (serial.SerialException, OSError, TypeError) as e:
                if self.running:
                    self.inbox.put(("error", str(e)))
                self.running = False
                break
            if data:
                for cmd, payload in self.parser.feed(data):
                    self.inbox.put(("rx", cmd, payload))
