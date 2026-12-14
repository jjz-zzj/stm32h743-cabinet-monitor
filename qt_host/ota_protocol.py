# -*- coding: utf-8 -*-
"""STM32H743 A/B 分区自定义二进制 OTA 协议与双通道(TCP/串口)传输引擎"""
import socket
import struct
import time
import zlib
from dataclasses import dataclass
from typing import Optional, Tuple

import serial

OTA_SOF = b"\xAA\x55"
CMD_GET_INFO = 0x01
CMD_START    = 0x02
CMD_DATA     = 0x03
CMD_FINISH   = 0x04
CMD_ABORT    = 0x05

SLOT_A_ADDR   = 0x08040000
SLOT_B_ADDR   = 0x08100000
SLOT_MAX_SIZE = 0x000C0000

ERR_TEXT = {
    0: "OK",
    1: "参数错误 (BAD_PARAM)",
    2: "槽位冲突：禁止覆盖当前运行槽 (BAD_SLOT)",
    3: "向量表校验失败：固件链接地址与目标槽不匹配 (BAD_VECTOR)",
    4: "Flash 擦除失败 (ERASE_FAIL)",
    5: "Flash 编程失败 (PROG_FAIL)",
    6: "CRC 校验失败 (CRC_FAIL)",
    7: "断点偏移不一致 (OFFSET_MISMATCH)",
    8: "BootMeta 元数据写入失败 (META_FAIL)",
}


def calc_crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc & 0xFFFF


def calc_crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def inspect_firmware_bin(data: bytes) -> Tuple[int, int, int, Optional[int]]:
    """解析 .bin 头部向量表与 CRC32，自动识别其编译目标槽位 (0=A, 1=B, None=非法)"""
    if len(data) < 1024:
        return 0, 0, 0, None
    msp, rst = struct.unpack("<II", data[:8])
    crc32 = calc_crc32(data)
    msp_ok = (0x20000000 <= msp <= 0x20020000) or (0x24000000 <= msp <= 0x24080000)
    if not msp_ok or (rst & 1) == 0:
        return msp, rst, crc32, None
    if SLOT_A_ADDR <= rst < SLOT_A_ADDR + SLOT_MAX_SIZE:
        return msp, rst, crc32, 0
    if SLOT_B_ADDR <= rst < SLOT_B_ADDR + SLOT_MAX_SIZE:
        return msp, rst, crc32, 1
    return msp, rst, crc32, None


def build_frame(cmd: int, seq: int, payload: bytes = b"") -> bytes:
    body = struct.pack("<BHH", cmd, seq & 0xFFFF, len(payload)) + payload
    crc = calc_crc16(body)
    return OTA_SOF + body + struct.pack("<H", crc)


@dataclass
class DeviceInfo:
    cur_slot: int
    boot_state: int
    ota_cnt: int
    rb_cnt: int
    resume_offset: int
    resume_total: int
    cur_ver: str
    slot_a_ver: str
    slot_b_ver: str
    max_chunk: int

    @property
    def cur_slot_char(self) -> str:
        return "B" if self.cur_slot == 1 else "A"

    @property
    def target_slot(self) -> int:
        return 0 if self.cur_slot == 1 else 1

    @property
    def target_slot_char(self) -> str:
        return "B" if self.target_slot == 1 else "A"


class OtaClient:
    """支持以太网 TCP (W5500 :6000) 与 串口 (RS485/TTL) 双通道的统一 OTA 客户端"""

    def __init__(self, mode: str, host: str = "192.168.10.100", port: int = 6000,
                 com_port: str = "COM18", baud: int = 9600, timeout: float = 4.0):
        self.mode = mode  # "tcp" or "serial"
        self.host = host
        self.port = port
        self.com_port = com_port
        self.baud = baud
        self.timeout = timeout
        self.sock: Optional[socket.socket] = None
        self.ser: Optional[serial.Serial] = None
        self.seq = 0

    def connect(self):
        self.close()
        if self.mode == "tcp":
            self.sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
            self.sock.settimeout(self.timeout)
        else:
            self.ser = serial.Serial(self.com_port, self.baud, timeout=0.05)
            self.ser.reset_input_buffer()

    def close(self):
        if self.sock:
            try:
                self.sock.close()
            except Exception:
                pass
            self.sock = None
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None

    def _write(self, data: bytes):
        if self.mode == "tcp":
            assert self.sock is not None
            self.sock.sendall(data)
        else:
            assert self.ser is not None
            self.ser.write(data)
            self.ser.flush()

    def _read_exact(self, n: int, deadline: float) -> bytes:
        buf = bytearray()
        while len(buf) < n:
            rem = deadline - time.time()
            if rem <= 0:
                raise TimeoutError(f"等待响应超时 (已收 {len(buf)}/{n} 字节)")
            if self.mode == "tcp":
                assert self.sock is not None
                self.sock.settimeout(min(rem, 0.5))
                try:
                    chunk = self.sock.recv(n - len(buf))
                except socket.timeout:
                    continue
                if not chunk:
                    raise ConnectionError("远端主动断开了 TCP 连接")
                buf.extend(chunk)
            else:
                assert self.ser is not None
                chunk = self.ser.read(n - len(buf))
                if chunk:
                    buf.extend(chunk)
        return bytes(buf)

    def transact(self, cmd: int, payload: bytes = b"", timeout: Optional[float] = None) -> Tuple[int, bytes]:
        self.seq = (self.seq + 1) & 0xFFFF
        frame = build_frame(cmd, self.seq, payload)
        self._write(frame)

        deadline = time.time() + (timeout if timeout is not None else self.timeout)
        # 同步帧头 0xAA 0x55
        while True:
            b0 = self._read_exact(1, deadline)
            if b0[0] == 0xAA:
                b1 = self._read_exact(1, deadline)
                if b1[0] == 0x55:
                    break
        hdr = self._read_exact(5, deadline)
        rcmd, rseq, rlen = struct.unpack("<BHH", hdr)
        body = self._read_exact(rlen, deadline) if rlen > 0 else b""
        rcrc_b = self._read_exact(2, deadline)
        (rcrc,) = struct.unpack("<H", rcrc_b)
        if calc_crc16(hdr + body) != rcrc:
            raise ValueError("响应帧 CRC-16 校验失败")
        if rcmd != (cmd | 0x80):
            raise ValueError(f"响应命令码不匹配: 0x{rcmd:02X}")
        return rcmd, body

    def get_info(self) -> DeviceInfo:
        _, pl = self.transact(CMD_GET_INFO, b"")
        if len(pl) < 40:
            raise ValueError("GET_INFO 响应长度不足")
        cur_slot, boot_state, ota_cnt, rb_cnt, res_off, res_tot = struct.unpack("<BBHHII", pl[:14])
        cur_ver = pl[14:22].split(b"\x00", 1)[0].decode("ascii", errors="ignore")
        sa_ver  = pl[22:30].split(b"\x00", 1)[0].decode("ascii", errors="ignore")
        sb_ver  = pl[30:38].split(b"\x00", 1)[0].decode("ascii", errors="ignore")
        (max_chunk,) = struct.unpack("<H", pl[38:40])
        return DeviceInfo(cur_slot, boot_state, ota_cnt, rb_cnt, res_off, res_tot, cur_ver, sa_ver, sb_ver, max_chunk)

    def ota_start(self, target_slot: int, total_size: int, crc32: int, new_ver: str) -> Tuple[int, int]:
        ver_b = new_ver.encode("ascii", errors="ignore")[:7].ljust(8, b"\x00")
        pl = struct.pack("<B3xII", target_slot, total_size, crc32) + ver_b
        # 扇区擦除耗时约 1.5s，给足 8 秒超时
        _, resp = self.transact(CMD_START, pl, timeout=8.0)
        status, resume_off = struct.unpack("<BI", resp[:5])
        return status, resume_off

    def ota_data(self, offset: int, chunk: bytes) -> Tuple[int, int]:
        pl = struct.pack("<I", offset) + chunk
        _, resp = self.transact(CMD_DATA, pl, timeout=4.0)
        status, next_off = struct.unpack("<BI", resp[:5])
        return status, next_off

    def ota_finish(self) -> Tuple[int, int]:
        _, resp = self.transact(CMD_FINISH, b"", timeout=6.0)
        status, calc_crc = struct.unpack("<BI", resp[:5])
        return status, calc_crc

    def ota_abort(self) -> int:
        _, resp = self.transact(CMD_ABORT, b"", timeout=3.0)
        return resp[0]
