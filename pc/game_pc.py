"""게임기 PC 프로그램
실행: pip install pyserial  →  python game_pc.py
"""
import datetime
import json
import os
import queue
import tkinter as tk
from tkinter import messagebox, simpledialog, ttk

import serial.tools.list_ports

from protocol import (CMD_BRIGHT, CMD_FAN, CMD_GAMETIME, CMD_HOLD, CMD_LEVEL, CMD_NAMES, CMD_PING,
                      CMD_POWER, CMD_START, CMD_STATUS, CMD_STOP, ERR_NAMES, MODE_NAMES,
                      MODE_TIMING, MODE_WHACK, RSP_SENSOR, STATE_NAMES, SerialLink, decode,
                      hexstr)

RANK_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ranking.json")
FONT = "Malgun Gothic"
HISTORY = 60          # 온도 그래프: 2초 x 60 = 2분


class Ranking:
    def __init__(self, path):
        self.path = path
        self.data = {"1": [], "2": []}
        try:
            with open(path, encoding="utf-8") as f:
                loaded = json.load(f)
            for k in ("1", "2"):
                self.data[k] = list(loaded.get(k, []))
        except (OSError, ValueError):
            pass

    def entries(self, mode):
        return self.data[str(mode)]

    def qualifies(self, mode, score):
        e = self.entries(mode)
        return score > 0 and (len(e) < 10 or score > e[-1]["score"])

    def add(self, mode, name, score, level):
        e = self.entries(mode)
        e.append({"name": name, "score": score, "level": level,
                  "date": datetime.datetime.now().strftime("%m-%d %H:%M")})
        e.sort(key=lambda x: x["score"], reverse=True)
        del e[10:]
        self.save()

    def clear(self):
        self.data = {"1": [], "2": []}
        self.save()

    def save(self):
        with open(self.path, "w", encoding="utf-8") as f:
            json.dump(self.data, f, ensure_ascii=False, indent=2)


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("게임기 컨트롤러")
        self.geometry("1180x720")
        self.minsize(1080, 660)

        self.inbox = queue.Queue()
        self.link = SerialLink(self.inbox)
        self.ranking = Ranking(RANK_FILE)

        self.game_mode = MODE_TIMING
        self.game_total = 30
        self.dev_state = None
        self.temp_hist = []

        self.port_var = tk.StringVar()
        self.mode_var = tk.IntVar(value=MODE_TIMING)
        self.level_var = tk.IntVar(value=1)
        self.time_var = tk.IntVar(value=30)
        self.fan_auto_var = tk.BooleanVar(value=True)
        self.fan_var = tk.IntVar(value=150)
        self.bright_auto_var = tk.BooleanVar(value=True)
        self.bright_var = tk.IntVar(value=60)
        self.hide_sensor_var = tk.BooleanVar(value=True)

        self._build_ui()
        self.refresh_ports()
        self.protocol("WM_DELETE_WINDOW", self.on_close)
        self.after(20, self.poll)

    # ---------- 화면 구성 ----------
    def _build_ui(self):
        style = ttk.Style(self)
        style.configure("TLabelframe.Label", font=(FONT, 10, "bold"))
        style.configure("Big.TButton", font=(FONT, 11, "bold"), padding=6)

        top = ttk.Frame(self, padding=(10, 8))
        top.pack(fill="x")
        ttk.Label(top, text="포트").pack(side="left")
        self.port_box = ttk.Combobox(top, textvariable=self.port_var, width=28)
        self.port_box.pack(side="left", padx=6)
        ttk.Button(top, text="새로고침", command=self.refresh_ports).pack(side="left")
        self.conn_btn = ttk.Button(top, text="연결", command=self.toggle_connect)
        self.conn_btn.pack(side="left", padx=6)
        self.conn_lbl = ttk.Label(top, text="연결 안 됨", foreground="gray")
        self.conn_lbl.pack(side="left", padx=10)
        self.msg_lbl = ttk.Label(top, text="", font=(FONT, 10))
        self.msg_lbl.pack(side="right")

        body = ttk.Frame(self, padding=(10, 0, 10, 10))
        body.pack(fill="both", expand=True)
        for c, w in enumerate((5, 4, 5)):
            body.columnconfigure(c, weight=w)
        body.rowconfigure(0, weight=1)

        self._build_game(ttk.Frame(body))
        self._build_device(ttk.Frame(body))
        self._build_side(ttk.Frame(body))

    def _build_game(self, col):
        col.grid(row=0, column=0, sticky="nsew", padx=(0, 8))
        board = ttk.LabelFrame(col, text="게임 현황", padding=10)
        board.pack(fill="both", expand=True)

        self.state_lbl = ttk.Label(board, text="-", font=(FONT, 14, "bold"))
        self.state_lbl.pack(anchor="w")
        self.menu_lbl = ttk.Label(board, text="모드 -  ·  레벨 -", font=(FONT, 11))
        self.menu_lbl.pack(anchor="w", pady=(2, 6))
        self.score_lbl = tk.Label(board, text="0", font=(FONT, 60, "bold"), fg="#1f4e9a")
        self.score_lbl.pack()
        self.info_lbl = ttk.Label(board, text="", font=(FONT, 14))
        self.info_lbl.pack()
        self.progress = ttk.Progressbar(board, maximum=100, value=0)
        self.progress.pack(fill="x", pady=6)
        self.hit_lbl = tk.Label(board, text="", font=(FONT, 16, "bold"))
        self.hit_lbl.pack(pady=(0, 6))
        ttk.Label(board, text="최근 기록").pack(anchor="w")
        self.feed = tk.Listbox(board, height=7, font=(FONT, 10))
        self.feed.pack(fill="both", expand=True)

        ctrl = ttk.LabelFrame(col, text="게임 조작", padding=10)
        ctrl.pack(fill="x", pady=(8, 0))
        row = ttk.Frame(ctrl)
        row.pack(fill="x")
        ttk.Label(row, text="모드").pack(side="left")
        for m in (MODE_TIMING, MODE_WHACK):
            ttk.Radiobutton(row, text=MODE_NAMES[m], value=m, variable=self.mode_var).pack(side="left", padx=4)
        row = ttk.Frame(ctrl)
        row.pack(fill="x", pady=4)
        ttk.Label(row, text="레벨").pack(side="left")
        for lv in (1, 2, 3):
            ttk.Radiobutton(row, text=str(lv), value=lv, variable=self.level_var).pack(side="left", padx=4)
        ttk.Label(row, text="   제한 시간(초)").pack(side="left")
        ttk.Spinbox(row, from_=10, to=120, increment=5, width=5, textvariable=self.time_var).pack(side="left", padx=4)
        row = ttk.Frame(ctrl)
        row.pack(fill="x", pady=(4, 0))
        ttk.Button(row, text="게임 시작", style="Big.TButton", command=self.start_game).pack(side="left", expand=True, fill="x")
        ttk.Button(row, text="중지", style="Big.TButton", command=lambda: self.send(CMD_STOP)).pack(side="left", expand=True, fill="x", padx=4)
        ttk.Button(row, text="설정 적용", style="Big.TButton", command=self.apply_settings).pack(side="left", expand=True, fill="x")

    def _build_device(self, col):
        col.grid(row=0, column=1, sticky="nsew", padx=(0, 8))
        sens = ttk.LabelFrame(col, text="센서", padding=10)
        sens.pack(fill="x")
        self.sensor_lbls = {}
        for key, name in (("temp", "온도"), ("hum", "습도"), ("light", "조도"), ("dist", "거리"),
                          ("fan", "팬 속도"), ("bright", "링 밝기"), ("power", "전원")):
            r = ttk.Frame(sens)
            r.pack(fill="x", pady=1)
            ttk.Label(r, text=name, width=8).pack(side="left")
            lbl = ttk.Label(r, text="-", font=(FONT, 11, "bold"))
            lbl.pack(side="left")
            self.sensor_lbls[key] = lbl
        ttk.Label(sens, text="온도 변화 (최근 2분)").pack(anchor="w", pady=(6, 0))
        self.graph = tk.Canvas(sens, height=110, bg="white", highlightthickness=1, highlightbackground="#ccc")
        self.graph.pack(fill="x")

        dev = ttk.LabelFrame(col, text="장치 제어", padding=10)
        dev.pack(fill="x", pady=(8, 0))
        ttk.Checkbutton(dev, text="팬 자동 (온도 기준)", variable=self.fan_auto_var).pack(anchor="w")
        r = ttk.Frame(dev)
        r.pack(fill="x")
        ttk.Scale(r, from_=0, to=255, variable=self.fan_var, orient="horizontal").pack(side="left", fill="x", expand=True)
        ttk.Button(r, text="팬 적용", command=self.apply_fan).pack(side="left", padx=(6, 0))
        ttk.Checkbutton(dev, text="밝기 자동 (조도 기준)", variable=self.bright_auto_var).pack(anchor="w", pady=(8, 0))
        r = ttk.Frame(dev)
        r.pack(fill="x")
        ttk.Scale(r, from_=5, to=255, variable=self.bright_var, orient="horizontal").pack(side="left", fill="x", expand=True)
        ttk.Button(r, text="밝기 적용", command=self.apply_bright).pack(side="left", padx=(6, 0))
        r = ttk.Frame(dev)
        r.pack(fill="x", pady=(10, 0))
        ttk.Button(r, text="전원 켜기", command=lambda: self.send(CMD_POWER, [1])).pack(side="left", expand=True, fill="x")
        ttk.Button(r, text="절전", command=lambda: self.send(CMD_POWER, [0])).pack(side="left", expand=True, fill="x", padx=4)
        r = ttk.Frame(dev)
        r.pack(fill="x", pady=(4, 0))
        ttk.Button(r, text="PING", command=lambda: self.send(CMD_PING)).pack(side="left", expand=True, fill="x")
        ttk.Button(r, text="상태 요청", command=lambda: self.send(CMD_STATUS)).pack(side="left", expand=True, fill="x", padx=4)

    def _build_side(self, col):
        col.grid(row=0, column=2, sticky="nsew")
        rank = ttk.LabelFrame(col, text="랭킹 TOP 10", padding=6)
        rank.pack(fill="both", expand=True)
        self.rank_tabs = ttk.Notebook(rank)
        self.rank_tabs.pack(fill="both", expand=True)
        self.rank_trees = {}
        for m in (MODE_TIMING, MODE_WHACK):
            tree = ttk.Treeview(self.rank_tabs, columns=("rank", "name", "score", "level", "date"),
                                show="headings", height=10)
            for c, t, w in (("rank", "순위", 40), ("name", "이름", 100), ("score", "점수", 60),
                            ("level", "레벨", 45), ("date", "날짜", 90)):
                tree.heading(c, text=t)
                tree.column(c, width=w, anchor="center")
            self.rank_tabs.add(tree, text=MODE_NAMES[m])
            self.rank_trees[m] = tree
        ttk.Button(rank, text="랭킹 초기화", command=self.clear_ranking).pack(anchor="e", pady=(4, 0))
        self.refresh_ranking()

        logf = ttk.LabelFrame(col, text="통신 로그", padding=6)
        logf.pack(fill="both", expand=True, pady=(8, 0))
        ttk.Checkbutton(logf, text="SENSOR 패킷 숨기기", variable=self.hide_sensor_var).pack(anchor="w")
        frame = ttk.Frame(logf)
        frame.pack(fill="both", expand=True)
        self.log = tk.Text(frame, height=10, font=("Consolas", 9), state="disabled")
        sb = ttk.Scrollbar(frame, command=self.log.yview)
        self.log.configure(yscrollcommand=sb.set)
        self.log.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")

    # ---------- 연결 ----------
    def refresh_ports(self):
        ports = [p.device for p in serial.tools.list_ports.comports()]
        self.port_box["values"] = ports
        if ports and not self.port_var.get():
            self.port_var.set(ports[0])

    def toggle_connect(self):
        if self.link.connected:
            self.link.close()
            self.set_connected(False)
            return
        port = self.port_var.get().strip()
        if not port:
            messagebox.showwarning("포트", "포트를 선택하세요.")
            return
        try:
            self.link.open(port)
        except Exception as e:
            messagebox.showerror("연결 실패", f"{port} 를 열 수 없습니다.\n시리얼 모니터가 켜져 있으면 닫으세요.\n\n{e}")
            return
        self.set_connected(True)
        self.notify("보드 재시작 대기 중...", "gray")
        self.after(2200, lambda: (self.send(CMD_PING), self.send(CMD_STATUS)))

    def set_connected(self, on):
        self.conn_btn.configure(text="연결 해제" if on else "연결")
        self.conn_lbl.configure(text=f"연결됨 ({self.port_var.get()})" if on else "연결 안 됨",
                                foreground="green" if on else "gray")

    def send(self, cmd, data=b""):
        if not self.link.connected:
            self.notify("먼저 보드에 연결하세요.", "red")
            return
        self.link.send(cmd, bytes(data))

    def on_close(self):
        self.link.close()
        self.destroy()

    # ---------- 명령 ----------
    def _time_value(self):
        try:
            return max(10, min(120, int(self.time_var.get())))
        except (tk.TclError, ValueError):
            return 30

    def start_game(self):
        self.send(CMD_START, [self.mode_var.get(), self.level_var.get()])

    def apply_settings(self):
        self.send(CMD_LEVEL, [self.level_var.get()])
        self.send(CMD_GAMETIME, [self._time_value()])

    def apply_fan(self):
        self.send(CMD_FAN, [0 if self.fan_auto_var.get() else 1, int(self.fan_var.get())])

    def apply_bright(self):
        self.send(CMD_BRIGHT, [0 if self.bright_auto_var.get() else 1, max(5, int(self.bright_var.get()))])

    # ---------- 수신 처리 ----------
    def poll(self):
        try:
            while True:
                item = self.inbox.get_nowait()
                kind = item[0]
                if kind == "rx":
                    self.on_packet(item[1], item[2])
                elif kind == "tx":
                    self.write_log("TX", item[1], item[2])
                elif kind == "error":
                    self.link.close()
                    self.set_connected(False)
                    self.notify("연결이 끊겼습니다: " + item[1], "red")
        except queue.Empty:
            pass
        self.after(20, self.poll)

    def on_packet(self, cmd, data):
        if not (cmd == RSP_SENSOR and self.hide_sensor_var.get()):
            self.write_log("RX", cmd, data)
        p = decode(cmd, data)
        if p is None:
            self.notify(f"알 수 없는 패킷 0x{cmd:02X}", "red")
            return
        handler = getattr(self, "on_" + p["type"], None)
        if handler:
            handler(p)

    def on_ack(self, p):
        self.notify(f"처리됨: {CMD_NAMES.get(p['cmd'], hex(p['cmd']))}", "green")

    def on_nak(self, p):
        self.notify(f"거부됨: {CMD_NAMES.get(p['cmd'], hex(p['cmd']))} ({ERR_NAMES.get(p['err'], p['err'])})", "red")

    def on_status(self, p):
        self.on_state(p)
        self.on_menu(p)
        self.score_lbl.configure(text=str(p["score"]))
        self.fan_auto_var.set(p["fan_manual"] == 0)
        self.bright_auto_var.set(p["bright_manual"] == 0)
        self.sensor_lbls["fan"].configure(text=str(p["fan"]))
        self.sensor_lbls["bright"].configure(text=str(p["bright"]))
        if p["state"] == 3:
            self.game_mode = p["mode"]
            self.game_total = p["game_time"]
            self.on_tick({"value": p["info"]})

    def on_sensor(self, p):
        s = self.sensor_lbls
        s["temp"].configure(text="오류" if p["temp"] is None else f"{p['temp']:.1f} °C")
        s["hum"].configure(text="오류" if p["hum"] is None else f"{p['hum']:.1f} %")
        s["light"].configure(text=f"{p['light']} / 1023")
        s["dist"].configure(text="-" if p["dist"] is None else f"{p['dist']} cm")
        s["fan"].configure(text="정지" if p["fan"] == 0 else f"{p['fan']} / 255")
        s["bright"].configure(text=f"{p['bright']} / 255")
        if p["temp"] is not None:
            self.temp_hist.append(p["temp"])
            del self.temp_hist[:-HISTORY]
            self.draw_graph()

    def on_state(self, p):
        st = p["state"]
        self.dev_state = st
        self.state_lbl.configure(text=f"상태: {STATE_NAMES.get(st, st)}")
        self.sensor_lbls["power"].configure(text="절전 (릴레이 OFF)" if st == 0 else "켜짐")
        if st == 2:
            self.hit_lbl.configure(text="준비...", fg="#c08000")

    def on_menu(self, p):
        self.mode_var.set(p["mode"])
        self.level_var.set(p["level"])
        self.time_var.set(p["game_time"])
        self.menu_lbl.configure(text=f"모드 {MODE_NAMES.get(p['mode'], '-')}  ·  레벨 {p['level']}  ·  제한 {p['game_time']}초")

    def on_game(self, p):
        name = MODE_NAMES.get(p["mode"], "-")
        if p["kind"] == 0:
            self.game_mode = p["mode"]
            self.game_total = self._time_value()
            self.score_lbl.configure(text="0")
            self.feed.delete(0, "end")
            self.hit_lbl.configure(text="시작!", fg="#1f4e9a")
            self.add_feed(f"{name} 레벨 {p['level']} 시작")
        elif p["kind"] == 1:
            self.score_lbl.configure(text=str(p["score"]))
            msg = "신기록!" if p["new_best"] else "게임 종료"
            self.hit_lbl.configure(text=f"{msg} {p['score']}점", fg="#d04000" if p["new_best"] else "#555")
            self.add_feed(f"종료: {p['score']}점")
            if self.ranking.qualifies(p["mode"], p["score"]):
                self.send(CMD_HOLD, [1])
                self.after(300, lambda: self.ask_name(p["mode"], p["score"], p["level"]))
        else:
            reason = "근접 감지로 정지" if p["kind"] == 3 else "중단됨"
            self.hit_lbl.configure(text=reason, fg="#c62020" if p["kind"] == 3 else "#555")
            self.add_feed(reason)
            self.info_lbl.configure(text="")
            self.progress.configure(value=0)

    def on_hit(self, p):
        prev = int(self.score_lbl.cget("text") or 0)
        diff = p["score"] - prev
        self.score_lbl.configure(text=str(p["score"]))
        if p["result"] == 2:
            text, color = f"황금 두더지! +{diff}", "#c89000"
        elif p["result"] == 1:
            text, color = f"성공! +{diff}", "#1a8a1a"
        elif self.game_mode == MODE_WHACK:
            text, color = f"꽝! {diff}" if diff else "꽝!", "#c62020"
        else:
            text, color = "실패!", "#c62020"
        self.hit_lbl.configure(text=text, fg=color)
        self.add_feed(f"버튼{p['button']}  {text}  → {p['score']}점")

    def on_tick(self, p):
        v = p["value"]
        if self.game_mode == MODE_TIMING:
            self.info_lbl.configure(text="생명 " + "♥" * v + "♡" * (3 - v))
            self.progress.configure(value=v * 100 / 3)
        else:
            self.info_lbl.configure(text=f"남은 시간 {v}초")
            self.progress.configure(value=v * 100 / max(1, self.game_total))

    # ---------- 화면 도우미 ----------
    def notify(self, text, color="black"):
        self.msg_lbl.configure(text=text, foreground=color)

    def add_feed(self, text):
        self.feed.insert(0, datetime.datetime.now().strftime("%H:%M:%S  ") + text)
        self.feed.delete(50, "end")

    def write_log(self, direction, cmd, data):
        line = f"{datetime.datetime.now():%H:%M:%S} {direction} {CMD_NAMES.get(cmd, hex(cmd)):<12} {hexstr(cmd, data)}\n"
        self.log.configure(state="normal")
        self.log.insert("end", line)
        if int(self.log.index("end-1c").split(".")[0]) > 500:
            self.log.delete("1.0", "100.0")
        self.log.see("end")
        self.log.configure(state="disabled")

    def draw_graph(self):
        c = self.graph
        c.delete("all")
        w = c.winfo_width() or 300
        h = c.winfo_height() or 110
        data = self.temp_hist
        if len(data) < 2:
            return
        lo, hi = min(data) - 0.5, max(data) + 0.5
        pts = []
        for i, v in enumerate(data):
            x = 30 + (w - 40) * i / (HISTORY - 1)
            y = h - 10 - (h - 20) * (v - lo) / (hi - lo)
            pts += [x, y]
        c.create_text(4, 10, text=f"{hi:.1f}", anchor="w", font=(FONT, 8), fill="#888")
        c.create_text(4, h - 10, text=f"{lo:.1f}", anchor="w", font=(FONT, 8), fill="#888")
        c.create_line(*pts, fill="#d04000", width=2)

    def refresh_ranking(self):
        for m, tree in self.rank_trees.items():
            tree.delete(*tree.get_children())
            for i, e in enumerate(self.ranking.entries(m), 1):
                tree.insert("", "end", values=(i, e["name"], e["score"], e["level"], e["date"]))

    def ask_name(self, mode, score, level):
        try:
            name = simpledialog.askstring("랭킹 등록", f"{MODE_NAMES[mode]} {score}점!\n이름을 입력하세요.\n(입력하는 동안 게임기는 대기합니다)", parent=self)
        finally:
            self.send(CMD_HOLD, [0])
        if name:
            self.ranking.add(mode, name.strip()[:12], score, level)
            self.refresh_ranking()
            self.rank_tabs.select(0 if mode == MODE_TIMING else 1)

    def clear_ranking(self):
        if messagebox.askyesno("랭킹 초기화", "모든 랭킹 기록을 지울까요?"):
            self.ranking.clear()
            self.refresh_ranking()


if __name__ == "__main__":
    App().mainloop()
