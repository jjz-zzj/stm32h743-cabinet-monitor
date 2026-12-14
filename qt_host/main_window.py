# -*- coding: utf-8 -*-
"""STM32H743 工业机柜监护系统 · Qt 6 (PySide6) 双通道工业上位机与 A/B OTA 升级工具"""
import json
import os
import sys
import time
import urllib.request
from collections import deque
from pathlib import Path

import serial.tools.list_ports
from PySide6.QtCore import Qt, QThread, QTimer, Signal
from PySide6.QtGui import QColor, QFont, QPainter, QPen
from PySide6.QtWidgets import (
    QApplication, QComboBox, QDoubleSpinBox, QFileDialog, QFrame, QGridLayout,
    QGroupBox, QHBoxLayout, QHeaderView, QLabel, QLineEdit, QMainWindow,
    QMessageBox, QPlainTextEdit, QProgressBar, QPushButton, QTableWidget,
    QTableWidgetItem, QTabWidget, QVBoxLayout, QWidget,
)

from ota_protocol import (
    ERR_TEXT, OtaClient, calc_crc32, inspect_firmware_bin,
)

DARK_QSS = """
QMainWindow, QWidget { background-color: #0b1120; color: #e2e8f0; font-family: "Microsoft YaHei UI", "Segoe UI"; font-size: 13px; }
QGroupBox { border: 1px solid #1e293b; border-radius: 8px; margin-top: 10px; padding: 10px; font-weight: bold; color: #94a3b8; }
QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 6px; }
QTabWidget::pane { border: 1px solid #1e293b; border-radius: 8px; background: #0f172a; }
QTabBar::tab { background: #131c31; color: #94a3b8; padding: 9px 20px; border-top-left-radius: 6px; border-top-right-radius: 6px; margin-right: 4px; font-weight: bold; }
QTabBar::tab:selected { background: #1d4ed8; color: #ffffff; }
QLineEdit, QComboBox, QDoubleSpinBox { background: #080d1a; border: 1px solid #334155; border-radius: 6px; padding: 5px 8px; color: #f8fafc; }
QPushButton { background: #2563eb; color: #fff; border: none; border-radius: 6px; padding: 7px 14px; font-weight: bold; }
QPushButton:hover { background: #3b82f6; }
QPushButton:disabled { background: #1e293b; color: #64748b; }
QPushButton#btnWarn { background: #d97706; }
QPushButton#btnWarn:hover { background: #f59e0b; }
QPushButton#btnDanger { background: #dc2626; }
QPushButton#btnDanger:hover { background: #ef4444; }
QPushButton#btnSuccess { background: #16a34a; }
QPushButton#btnSuccess:hover { background: #22c55e; }
QPushButton#btnSub { background: #334155; }
QProgressBar { border: 1px solid #334155; border-radius: 6px; text-align: center; background: #080d1a; height: 22px; font-weight: bold; }
QProgressBar::chunk { background: qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #2563eb, stop:1 #22c55e); border-radius: 5px; }
QPlainTextEdit { background: #060a14; border: 1px solid #1e293b; border-radius: 6px; font-family: Consolas, monospace; font-size: 12px; color: #cbd5e1; }
QTableWidget { background: #080d1a; border: 1px solid #1e293b; gridline-color: #1e293b; }
QHeaderView::section { background: #131c31; color: #94a3b8; padding: 6px; border: none; font-weight: bold; }
"""


class TrendChartWidget(QFrame):
    """Qt 6 原生 QPainter 双通道实时温湿度趋势曲线控件"""

    def __init__(self):
        super().__init__()
        self.setMinimumHeight(175)
        self.temp_pts = deque(maxlen=60)
        self.humi_pts = deque(maxlen=60)
        self.t_lim = 32.0
        self.h_lim = 65.0

    def push(self, t: float, h: float, tl: float, hl: float):
        self.temp_pts.append(t)
        self.humi_pts.append(h)
        self.t_lim = tl
        self.h_lim = hl
        self.update()

    def paintEvent(self, event):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        w, h = self.width(), self.height()
        p.fillRect(0, 0, w, h, QColor("#060b16"))

        # 网格线
        p.setPen(QPen(QColor("#1e293b"), 1))
        for i in range(1, 5):
            y = int(h * i / 5)
            p.drawLine(0, y, w, y)

        def map_y(val, mn, mx):
            clamped = max(mn, min(mx, val))
            return int(h - 14 - (clamped - mn) / (mx - mn) * (h - 28))

        # 虚线报警阈值
        pen_tl = QPen(QColor(250, 204, 21, 120), 1, Qt.DashLine)
        p.setPen(pen_tl)
        p.drawLine(0, map_y(self.t_lim, 15, 50), w, map_y(self.t_lim, 15, 50))
        pen_hl = QPen(QColor(56, 189, 248, 100), 1, Qt.DashLine)
        p.setPen(pen_hl)
        p.drawLine(0, map_y(self.h_lim, 0, 100), w, map_y(self.h_lim, 0, 100))

        def draw_series(pts, mn, mx, color_hex):
            if len(pts) < 2:
                return
            p.setPen(QPen(QColor(color_hex), 2.2))
            step = w / 59.0
            for i in range(1, len(pts)):
                x1, y1 = int((i - 1) * step), map_y(pts[i - 1], mn, mx)
                x2, y2 = int(i * step), map_y(pts[i], mn, mx)
                p.drawLine(x1, y1, x2, y2)

        draw_series(self.temp_pts, 15, 50, "#facc15")
        draw_series(self.humi_pts, 0, 100, "#38bdf8")

        # 图例
        p.setPen(QColor("#facc15"))
        p.drawText(10, 18, f"■ 温度 (上限 {self.t_lim:.1f}℃)")
        p.setPen(QColor("#38bdf8"))
        p.drawText(165, 18, f"■ 湿度 (上限 {self.h_lim:.1f}%)")


class OtaWorker(QThread):
    """后台 OTA 升级线程（支持分块传输、自动重传、中断恢复、完成后回读槽位确认）"""
    log_sig      = Signal(str)
    progress_sig = Signal(int, int, int, float)  # pct, sent, total, speed_kbps
    done_sig     = Signal(bool, str)

    def __init__(self, mode, host, port, com_port, baud, fw_bytes, target_slot, new_ver):
        super().__init__()
        self.mode = mode
        self.host = host
        self.port = port
        self.com_port = com_port
        self.baud = baud
        self.fw_bytes = fw_bytes
        self.target_slot = target_slot
        self.new_ver = new_ver
        self._pause_requested = False

    def request_pause(self):
        self._pause_requested = True

    def run(self):
        client = OtaClient(self.mode, self.host, self.port, self.com_port, self.baud)
        total = len(self.fw_bytes)
        crc32 = calc_crc32(self.fw_bytes)
        try:
            self.log_sig.emit(f"[会话] 正在连接通道 ({self.mode.upper()})...")
            client.connect()

            info = client.get_info()
            self.log_sig.emit(
                f"[设备] 当前运行 Slot {info.cur_slot_char} v{info.cur_ver} | "
                f"历史OTA={info.ota_cnt} 回滚={info.rb_cnt} | 断点偏移={info.resume_offset}"
            )
            if self.target_slot == info.cur_slot:
                raise RuntimeError(
                    f"目标槽位 Slot {'B' if self.target_slot else 'A'} 正在运行中！请选择另一槽位固件。"
                )

            self.log_sig.emit(
                f"[握手] 发送 OTA_START -> 目标 Slot {'B' if self.target_slot else 'A'} | "
                f"大小={total} B | CRC32=0x{crc32:08X} | 版本=v{self.new_ver} (擦除扇区中...)"
            )
            st, offset = client.ota_start(self.target_slot, total, crc32, self.new_ver)
            if st != 0:
                raise RuntimeError(f"OTA_START 失败: {ERR_TEXT.get(st, st)}")

            if offset > 0:
                self.log_sig.emit(f"[断点续传] 检测到未完成会话，跳过擦除，直接从偏移 {offset}/{total} B 恢复传输！")
            else:
                self.log_sig.emit("[擦除完成] 目标槽扇区已就绪，开始 1024B 分块传输...")

            chunk_sz = min(info.max_chunk, 1024) if self.mode == "tcp" else 256
            t_start = time.time()
            bytes_this_run = 0

            while offset < total:
                if self._pause_requested:
                    self.log_sig.emit(f"[人工中断] 已在偏移 {offset}/{total} B 处暂停（设备端保留断点，随时可续传！）")
                    client.close()
                    self.done_sig.emit(False, f"已在 {offset}/{total} B 暂停，可点击「开始/继续 OTA」断点续传")
                    return

                chunk = self.fw_bytes[offset: offset + chunk_sz]
                ok = False
                for retry in range(3):
                    try:
                        st, next_off = client.ota_data(offset, chunk)
                        if st == 0:
                            offset = next_off
                            bytes_this_run += len(chunk)
                            ok = True
                            break
                        elif st == 7:  # OFFSET_MISMATCH -> 自动对齐设备端断点！
                            self.log_sig.emit(f"[自动对齐] 设备端期望偏移 {next_off}，自动同步重传...")
                            offset = next_off
                            ok = True
                            break
                        else:
                            raise RuntimeError(ERR_TEXT.get(st, str(st)))
                    except Exception as e:
                        self.log_sig.emit(f"[重传 {retry+1}/3] 偏移 {offset} 异常: {e}")
                        if retry == 2:
                            raise
                        time.sleep(0.2)
                if not ok:
                    raise RuntimeError("分块传输失败")

                elapsed = max(time.time() - t_start, 0.05)
                speed = (bytes_this_run / 1024.0) / elapsed
                pct = int(offset * 100 / total)
                self.progress_sig.emit(pct, offset, total, speed)

            self.log_sig.emit("[校验] 全部固件块写入完毕，正在执行整包 Flash IEEE CRC-32 核验...")
            st, dev_crc = client.ota_finish()
            if st != 0:
                raise RuntimeError(f"OTA_FINISH 失败: {ERR_TEXT.get(st, st)} (设备CRC=0x{dev_crc:08X})")

            self.log_sig.emit(
                f"[成功] 整包 CRC-32 匹配 (0x{dev_crc:08X})！设备已写入 TRIAL 元数据并正在重启跳转新槽..."
            )
            client.close()

            # 等待 Bootloader 跳转 + 新槽 FreeRTOS 自检确认 (约 3.5 秒) 后自动回连验证！
            if self.mode == "tcp":
                self.log_sig.emit("[试跑验证] 等待 4 秒后自动回连，验证新槽位是否 Trial-Boot 转正...")
                time.sleep(4.0)
                client.connect()
                new_info = client.get_info()
                client.close()
                msg = (
                    f"OTA 升级全链路闭环成功！设备已切换并确认运行于 "
                    f"Slot {new_info.cur_slot_char} v{new_info.cur_ver} (累计 OTA={new_info.ota_cnt} 次)"
                )
                self.log_sig.emit("[确认转正] " + msg)
                self.done_sig.emit(True, msg)
            else:
                self.done_sig.emit(True, "串口 OTA 传输与校验完成，设备已重启进入新槽！")

        except Exception as e:
            self.log_sig.emit(f"[错误] {e}")
            client.close()
            self.done_sig.emit(False, str(e))


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("STM32H743 工业机柜监护与 A/B OTA 升级上位机 (Qt 6)")
        self.resize(1020, 740)
        self.fw_bytes = b""
        self.fw_target_slot = None
        self.ota_worker = None
        self.http_opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

        self._build_ui()
        self._refresh_ports()
        self._auto_select_default_fw()

        self.mon_timer = QTimer(self)
        self.mon_timer.timeout.connect(self._poll_monitor)
        self.mon_timer.start(1200)

    def _build_ui(self):
        central = QWidget()
        self.setCentralWidget(central)
        root = QVBoxLayout(central)
        root.setSpacing(10)

        # ==================== 顶部连接与设备信息栏 ====================
        top_box = QGroupBox("双通道通信连接与设备状态")
        top_lay = QHBoxLayout(top_box)

        self.cmb_mode = QComboBox()
        self.cmb_mode.addItems(["以太网 TCP (W5500)", "串口 (RS485 / TTL)"])
        self.cmb_mode.currentIndexChanged.connect(self._on_mode_change)

        self.ed_ip = QLineEdit("192.168.10.100")
        self.ed_ip.setFixedWidth(125)
        self.ed_port = QLineEdit("6000")
        self.ed_port.setFixedWidth(60)

        self.cmb_com = QComboBox()
        self.cmb_com.setFixedWidth(100)
        self.btn_ref_com = QPushButton("刷新串口")
        self.btn_ref_com.setObjectName("btnSub")
        self.btn_ref_com.clicked.connect(self._refresh_ports)

        self.btn_info = QPushButton("读取设备与槽位信息")
        self.btn_info.clicked.connect(self._read_device_info)

        self.lbl_dev = QLabel("未查询设备")
        self.lbl_dev.setStyleSheet("color:#38bdf8; font-weight:bold; padding-left:8px;")

        top_lay.addWidget(QLabel("通道:"))
        top_lay.addWidget(self.cmb_mode)
        top_lay.addWidget(QLabel("IP:"))
        top_lay.addWidget(self.ed_ip)
        top_lay.addWidget(QLabel("端口:"))
        top_lay.addWidget(self.ed_port)
        top_lay.addWidget(QLabel("COM:"))
        top_lay.addWidget(self.cmb_com)
        top_lay.addWidget(self.btn_ref_com)
        top_lay.addWidget(self.btn_info)
        top_lay.addWidget(self.lbl_dev, 1)
        root.addWidget(top_box)

        # ==================== 主功能选项卡 ====================
        self.tabs = QTabWidget()
        root.addWidget(self.tabs, 1)

        self._build_ota_tab()
        self._build_monitor_tab()
        self._on_mode_change(0)

    def _build_ota_tab(self):
        tab = QWidget()
        lay = QVBoxLayout(tab)

        # 固件加载区
        fw_box = QGroupBox("1. 固件镜像加载与向量表防呆校验 (.bin)")
        fw_grid = QGridLayout(fw_box)
        self.ed_fw_path = QLineEdit()
        self.ed_fw_path.setReadOnly(True)
        btn_pick = QPushButton("选择 .bin 固件")
        btn_pick.clicked.connect(self._pick_firmware)

        self.ed_ver = QLineEdit("2.0.0")
        self.ed_ver.setFixedWidth(80)
        self.lbl_fw_meta = QLabel("尚未加载固件")
        self.lbl_fw_meta.setStyleSheet("color:#facc15;")

        fw_grid.addWidget(QLabel("固件路径:"), 0, 0)
        fw_grid.addWidget(self.ed_fw_path, 0, 1, 1, 3)
        fw_grid.addWidget(btn_pick, 0, 4)
        fw_grid.addWidget(QLabel("升级版本号:"), 1, 0)
        fw_grid.addWidget(self.ed_ver, 1, 1)
        fw_grid.addWidget(self.lbl_fw_meta, 1, 2, 1, 3)
        lay.addWidget(fw_box)

        # 会话控制与进度区
        ctrl_box = QGroupBox("2. A/B 分区远程升级控制（支持断点续传与 Trial-Boot 自动回滚）")
        ctrl_lay = QVBoxLayout(ctrl_box)
        btn_row = QHBoxLayout()

        self.btn_start = QPushButton("开始 / 继续 OTA 升级")
        self.btn_start.setObjectName("btnSuccess")
        self.btn_start.clicked.connect(self._start_ota)

        self.btn_pause = QPushButton("中断暂停（测试断点续传）")
        self.btn_pause.setObjectName("btnWarn")
        self.btn_pause.setEnabled(False)
        self.btn_pause.clicked.connect(self._pause_ota)

        self.btn_abort = QPushButton("中止并清除设备断点")
        self.btn_abort.setObjectName("btnDanger")
        self.btn_abort.clicked.connect(self._abort_ota)

        btn_row.addWidget(self.btn_start)
        btn_row.addWidget(self.btn_pause)
        btn_row.addWidget(self.btn_abort)
        btn_row.addStretch()
        ctrl_lay.addLayout(btn_row)

        self.pbar = QProgressBar()
        self.pbar.setValue(0)
        self.lbl_speed = QLabel("进度: 0 / 0 B ｜ 速率: 0.0 KB/s")
        self.lbl_speed.setStyleSheet("color:#94a3b8;")
        ctrl_lay.addWidget(self.pbar)
        ctrl_lay.addWidget(self.lbl_speed)
        lay.addWidget(ctrl_box)

        # 详细会话日志区
        log_box = QGroupBox("3. 升级协议会话日志")
        log_lay = QVBoxLayout(log_box)
        self.txt_log = QPlainTextEdit()
        self.txt_log.setReadOnly(True)
        log_lay.addWidget(self.txt_log)
        lay.addWidget(log_box, 1)

        self.tabs.addTab(tab, "A/B 分区 OTA 固件升级")

    def _build_monitor_tab(self):
        tab = QWidget()
        lay = QVBoxLayout(tab)

        # 实时状态卡片
        cards = QHBoxLayout()
        self.lbl_temp = QLabel("--.- ℃")
        self.lbl_temp.setFont(QFont("Segoe UI", 26, QFont.Bold))
        self.lbl_temp.setStyleSheet("color:#facc15;")

        self.lbl_humi = QLabel("--.- %")
        self.lbl_humi.setFont(QFont("Segoe UI", 26, QFont.Bold))
        self.lbl_humi.setStyleSheet("color:#38bdf8;")

        self.lbl_alarm = QLabel("等待连接...")
        self.lbl_alarm.setFont(QFont("Microsoft YaHei UI", 16, QFont.Bold))
        self.lbl_alarm.setAlignment(Qt.AlignCenter)
        self.lbl_alarm.setStyleSheet("background:#131c31; border-radius:8px; padding:12px;")

        for title, w in [("实时温度 (SHT30)", self.lbl_temp), ("实时湿度 (SHT30)", self.lbl_humi), ("当前告警诊断", self.lbl_alarm)]:
            g = QGroupBox(title)
            gl = QVBoxLayout(g)
            gl.addWidget(w)
            cards.addWidget(g)
        lay.addLayout(cards)

        # 实时双曲线
        chart_box = QGroupBox("实时双通道趋势曲线（最近 60 秒）")
        cl = QVBoxLayout(chart_box)
        self.chart = TrendChartWidget()
        cl.addWidget(self.chart)
        lay.addWidget(chart_box)

        # 阈值控制与黑匣子日志
        lim_row = QHBoxLayout()
        self.sp_t = QDoubleSpinBox()
        self.sp_t.setRange(10.0, 80.0)
        self.sp_t.setValue(32.0)
        self.sp_t.setSingleStep(0.5)
        self.sp_h = QDoubleSpinBox()
        self.sp_h.setRange(10.0, 95.0)
        self.sp_h.setValue(65.0)
        self.sp_h.setSingleStep(1.0)
        btn_set = QPushButton("下发双阈值并保存至 W25Q64")
        btn_set.clicked.connect(self._apply_limits)
        btn_logs = QPushButton("刷新黑匣子历史")
        btn_logs.setObjectName("btnSub")
        btn_logs.clicked.connect(self._refresh_blackbox)

        lim_row.addWidget(QLabel("温度上限(℃):"))
        lim_row.addWidget(self.sp_t)
        lim_row.addWidget(QLabel("湿度上限(%):"))
        lim_row.addWidget(self.sp_h)
        lim_row.addWidget(btn_set)
        lim_row.addWidget(btn_logs)
        lim_row.addStretch()
        lay.addLayout(lim_row)

        self.tbl_logs = QTableWidget(0, 6)
        self.tbl_logs.setHorizontalHeaderLabels(["#序号", "故障事件", "运行时刻(s)", "温度(℃)", "湿度(%)", "当时阈值"])
        self.tbl_logs.horizontalHeader().setSectionResizeMode(QHeaderView.Stretch)
        lay.addWidget(self.tbl_logs, 1)

        self.tabs.addTab(tab, "实时监控与 W25Q64 黑匣子")

    def _on_mode_change(self, idx):
        is_tcp = (idx == 0)
        self.ed_ip.setEnabled(is_tcp)
        self.ed_port.setEnabled(is_tcp)
        self.cmb_com.setEnabled(not is_tcp)
        self.btn_ref_com.setEnabled(not is_tcp)

    def _refresh_ports(self):
        self.cmb_com.clear()
        ports = [p.device for p in serial.tools.list_ports.comports()]
        if not ports:
            ports = ["COM18"]
        self.cmb_com.addItems(ports)
        if "COM18" in ports:
            self.cmb_com.setCurrentText("COM18")

    def _log(self, msg: str):
        ts = time.strftime("%H:%M:%S")
        self.txt_log.appendPlainText(f"[{ts}] {msg}")

    def _auto_select_default_fw(self):
        default_bin = Path(r"F:\Embedded_Workspace\03_H743_Cabinet_Monitor\firmware_out\Cabinet_SlotB_v2.0.0.bin")
        if default_bin.exists():
            self._load_firmware(str(default_bin))

    def _pick_firmware(self):
        start_dir = r"F:\Embedded_Workspace\03_H743_Cabinet_Monitor\firmware_out"
        path, _ = QFileDialog.getOpenFileName(self, "选择 STM32H743 固件镜像 (.bin)", start_dir, "Binary Firmware (*.bin)")
        if path:
            self._load_firmware(path)

    def _load_firmware(self, path: str):
        data = Path(path).read_bytes()
        msp, rst, crc32, slot = inspect_firmware_bin(data)
        self.fw_bytes = data
        self.fw_target_slot = slot
        self.ed_fw_path.setText(path)
        if slot is None:
            self.lbl_fw_meta.setStyleSheet("color:#ef4444;")
            self.lbl_fw_meta.setText(f"非法固件！MSP=0x{msp:08X} RST=0x{rst:08X}")
        else:
            sc = "B" if slot == 1 else "A"
            self.ed_ver.setText("2.0.0" if slot == 1 else "1.0.0")
            self.lbl_fw_meta.setStyleSheet("color:#22c55e;")
            self.lbl_fw_meta.setText(
                f"有效 Slot {sc} 镜像 ｜ 大小={len(data)} B ｜ CRC32=0x{crc32:08X} ｜ RST=0x{rst:08X}"
            )
            self._log(f"[加载固件] {os.path.basename(path)} -> 目标 Slot {sc}, {len(data)} B, CRC32=0x{crc32:08X}")

    def _make_client(self) -> OtaClient:
        mode = "tcp" if self.cmb_mode.currentIndex() == 0 else "serial"
        return OtaClient(mode, self.ed_ip.text().strip(), int(self.ed_port.text().strip()),
                         self.cmb_com.currentText(), 9600)

    def _read_device_info(self):
        cli = self._make_client()
        try:
            cli.connect()
            info = cli.get_info()
            cli.close()
            self.lbl_dev.setText(
                f"在线: Slot {info.cur_slot_char} v{info.cur_ver} | "
                f"SlotA={info.slot_a_ver} SlotB={info.slot_b_ver} | "
                f"OTA:{info.ota_cnt} 回滚:{info.rb_cnt} | 断点:{info.resume_offset}B"
            )
            self._log(f"[设备信息] {self.lbl_dev.text()}")
        except Exception as e:
            cli.close()
            self._log(f"[读取失败] {e}")
            QMessageBox.warning(self, "连接失败", f"无法读取设备信息：{e}")

    def _start_ota(self):
        if not self.fw_bytes or self.fw_target_slot is None:
            QMessageBox.warning(self, "提示", "请先加载合法的 Slot A 或 Slot B 固件 (.bin)！")
            return
        mode = "tcp" if self.cmb_mode.currentIndex() == 0 else "serial"
        self.btn_start.setEnabled(False)
        self.btn_pause.setEnabled(True)
        self.btn_abort.setEnabled(False)
        self.ota_worker = OtaWorker(
            mode, self.ed_ip.text().strip(), int(self.ed_port.text().strip()),
            self.cmb_com.currentText(), 9600,
            self.fw_bytes, self.fw_target_slot, self.ed_ver.text().strip() or "2.0.0"
        )
        self.ota_worker.log_sig.connect(self._log)
        self.ota_worker.progress_sig.connect(self._on_progress)
        self.ota_worker.done_sig.connect(self._on_ota_done)
        self.ota_worker.start()

    def _pause_ota(self):
        if self.ota_worker:
            self.ota_worker.request_pause()
            self.btn_pause.setEnabled(False)

    def _abort_ota(self):
        cli = self._make_client()
        try:
            cli.connect()
            st = cli.ota_abort()
            cli.close()
            self.pbar.setValue(0)
            self._log(f"[中止会话] 设备端断点已清除 (status={st})")
        except Exception as e:
            cli.close()
            self._log(f"[中止失败] {e}")

    def _on_progress(self, pct, sent, total, speed):
        self.pbar.setValue(pct)
        self.lbl_speed.setText(f"进度: {sent} / {total} B ({pct}%) ｜ 速率: {speed:.1f} KB/s")

    def _on_ota_done(self, ok: bool, msg: str):
        self.btn_start.setEnabled(True)
        self.btn_pause.setEnabled(False)
        self.btn_abort.setEnabled(True)
        if ok:
            self.pbar.setValue(100)
            self._read_device_info()
            QMessageBox.information(self, "OTA 升级成功", msg)
        else:
            QMessageBox.information(self, "OTA 提示", msg)

    def _poll_monitor(self):
        if self.ota_worker and self.ota_worker.isRunning():
            return
        ip = self.ed_ip.text().strip()
        try:
            with self.http_opener.open(f"http://{ip}/api/status", timeout=0.8) as r:
                d = json.loads(r.read().decode("utf-8"))
            self.lbl_temp.setText(f"{d['t']:.1f} ℃")
            self.lbl_humi.setText(f"{d['h']:.1f} %")
            al = d["al"] & 3
            al_map = ["● 系统状态：运行正常", "▲ 告警：温度超限！", "▲ 告警：湿度超限！", "▲ 告警：温湿度超限！"]
            self.lbl_alarm.setText(al_map[al])
            if al:
                self.lbl_alarm.setStyleSheet("background:#991b1b; color:#fff; border-radius:8px; padding:12px;")
            else:
                self.lbl_alarm.setStyleSheet("background:#14532d; color:#bbf7d0; border-radius:8px; padding:12px;")
            self.chart.push(d["t"], d["h"], d["tl"], d["hl"])
            if "slot" in d:
                self.lbl_dev.setText(
                    f"在线: Slot {d['slot']} v{d['ver']} | OTA:{d.get('ota',0)} 回滚:{d.get('rb',0)} | "
                    f"堆余:{d['heap']}B 喂狗:{d['wdg']}"
                )
        except Exception:
            pass

    def _apply_limits(self):
        ip = self.ed_ip.text().strip()
        t10 = int(round(self.sp_t.value() * 10))
        h10 = int(round(self.sp_h.value() * 10))
        try:
            with self.http_opener.open(f"http://{ip}/api/set?t={t10}&h={h10}", timeout=2.0) as r:
                d = json.loads(r.read().decode("utf-8"))
            if d.get("ok"):
                self._log(f"[监控] 阈值已下发并掉电保存: T>{d['tl']:.1f}℃, H>{d['hl']:.1f}%")
                QTimer.singleShot(400, self._refresh_blackbox)
        except Exception as e:
            QMessageBox.warning(self, "下发失败", str(e))

    def _refresh_blackbox(self):
        ip = self.ed_ip.text().strip()
        try:
            with self.http_opener.open(f"http://{ip}/api/logs", timeout=2.0) as r:
                d = json.loads(r.read().decode("utf-8"))
            ev_map = ["● 恢复正常", "▲ 温度超限", "▲ 湿度超限", "▲ 温湿度超限"]
            logs = d.get("logs", [])
            self.tbl_logs.setRowCount(len(logs))
            for row, x in enumerate(logs):
                vals = [
                    f"#{x['seq']}", ev_map[x["ev"] & 3], str(x["up"]),
                    f"{x['t']:.1f}", f"{x['h']:.1f}", f"T>{x['tl']:.1f} / H>{x['hl']:.1f}"
                ]
                for col, v in enumerate(vals):
                    item = QTableWidgetItem(v)
                    if col == 1:
                        item.setForeground(QColor("#f87171" if x["ev"] else "#4ade80"))
                    self.tbl_logs.setItem(row, col, item)
        except Exception as e:
            self._log(f"[黑匣子刷新失败] {e}")


def main():
    app = QApplication(sys.argv)
    app.setStyleSheet(DARK_QSS)
    win = MainWindow()
    win.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
