#!/usr/bin/env python3
"""
串口稳定性压测与统计工具（适配 BLE Mesh 毕设 24h 连续运行验证）

用法：
  1) 安装依赖：python -m pip install pyserial
  2) 在线抓串口 24h：
     python serial_stress_test.py --port COM3 --baud 115200 --duration 86400 --out ../tests
  3) 离线分析已有日志（不需要串口）：
     python serial_stress_test.py --log ../tests/raw_log.txt --out ../tests

需要固件上报中带自增序号，例如：
  [DATA] seq=1024 rms=0.031 peak=0.214 level=1 ...
统计输出基于 seq 缺口计算丢包率；若你的字段名不同，用 --seq-re 自定义正则。
"""

import argparse
import csv
import os
import re
import sys
import time
from collections import Counter
from datetime import datetime

DEFAULT_SEQ_RE = r"seq=(\d+)"
DEFAULT_STAT_RE = (
    r"\[STAT\].*heap_min=(\d+).*free=(\d+)"
    r".*stack_adc=(\d+).*stack_mesh=(\d+).*stack_mqtt=(\d+)"
)


def parse_args():
    p = argparse.ArgumentParser(description="串口稳定性压测与统计")
    p.add_argument("--port", help="串口号，如 COM3；使用 --log 时可省略")
    p.add_argument("--baud", type=int, default=115200, help="波特率，默认 115200")
    p.add_argument("--duration", type=int, default=86400, help="采集时长（秒），默认 86400=24h")
    p.add_argument("--log", help="离线分析已有日志文件路径")
    p.add_argument("--out", default=".", help="输出目录，默认当前目录")
    p.add_argument("--seq-re", default=DEFAULT_SEQ_RE, help="提取自增序号的正则")
    p.add_argument("--stat-re", default=DEFAULT_STAT_RE, help="提取 [STAT] 内存统计的正则")
    return p.parse_args()


def collect(port, baud, duration, out_dir):
    try:
        import serial
    except ImportError:
        print("缺少 pyserial，请先执行: python -m pip install pyserial", file=sys.stderr)
        sys.exit(2)

    raw_path = os.path.join(out_dir, "raw_log.txt")
    start = time.monotonic()
    lines = 0
    print(f"开始采集 {port} @{baud}，持续 {duration}s，按 Ctrl+C 可提前结束并保存")
    with serial.Serial(port, baud, timeout=1) as ser, open(raw_path, "w", encoding="utf-8", errors="replace") as f:
        while time.monotonic() - start < duration:
            try:
                raw = ser.readline()
            except serial.SerialException as e:
                print(f"串口异常: {e}", file=sys.stderr)
                break
            if not raw:
                continue
            text = raw.decode("utf-8", errors="replace").rstrip("\r\n")
            stamp = datetime.now().strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]
            f.write(f"{stamp} {text}\n")
            lines += 1
            if lines % 500 == 0:
                print(f"  已采集 {lines} 行 / {int(time.monotonic() - start)}s", flush=True)
    return raw_path


def analyze(raw_path, seq_re, stat_re, out_dir):
    seq_pat = re.compile(seq_re)
    stat_pat = re.compile(stat_re)
    seqs = []
    stats = []
    total_lines = 0

    with open(raw_path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            total_lines += 1
            m = seq_pat.search(line)
            if m:
                seqs.append(int(m.group(1)))
            s = stat_pat.search(line)
            if s:
                stats.append([int(x) for x in s.groups()])

    summary = {
        "total_lines": total_lines,
        "frames": len(seqs),
        "dup_frames": 0,
        "lost_frames": 0,
        "loss_rate": 0.0,
        "max_gap": 0,
        "seq_min": None,
        "seq_max": None,
        "heap_min": None,
        "free_min": None,
        "stack_adc_min": None,
        "stack_mesh_min": None,
        "stack_mqtt_min": None,
        "stat_samples": len(stats),
    }

    if seqs:
        cnt = Counter(seqs)
        summary["seq_min"], summary["seq_max"] = min(seqs), max(seqs)
        summary["dup_frames"] = sum(v - 1 for v in cnt.values() if v > 1)
        uniq = sorted(cnt)
        expected = uniq[-1] - uniq[0] + 1
        summary["lost_frames"] = max(0, expected - len(uniq))
        summary["loss_rate"] = round(summary["lost_frames"] / expected * 100, 4) if expected else 0.0
        summary["max_gap"] = max((b - a - 1 for a, b in zip(uniq, uniq[1:])), default=0)

    if stats:
        cols = list(zip(*stats))
        for key, col in zip(
            ["heap_min", "free_min", "stack_adc_min", "stack_mesh_min", "stack_mqtt_min"], cols
        ):
            summary[key] = min(col)

    stat_path = os.path.join(out_dir, "serial_summary.txt")
    with open(stat_path, "w", encoding="utf-8") as f:
        f.write("串口稳定性压测统计\n")
        f.write(f"生成时间: {datetime.now():%Y-%m-%d %H:%M:%S}\n")
        f.write(f"原始日志: {raw_path}\n\n")
        labels = {
            "total_lines": "总日志行数",
            "frames": "解析到的数据帧数",
            "dup_frames": "重复帧数",
            "lost_frames": "丢失帧数（按序号缺口）",
            "loss_rate": "丢包率 (%)",
            "max_gap": "最大连续丢帧数",
            "seq_min": "起始序号",
            "seq_max": "结束序号",
            "heap_min": "heap_min 最小值 (B)",
            "free_min": "free heap 最小值 (B)",
            "stack_adc_min": "采集任务栈高水位最小值 (B)",
            "stack_mesh_min": "Mesh 任务栈高水位最小值 (B)",
            "stack_mqtt_min": "MQTT 任务栈高水位最小值 (B)",
            "stat_samples": "[STAT] 样本数",
        }
        for k, label in labels.items():
            f.write(f"{label}: {summary[k]}\n")

    csv_path = os.path.join(out_dir, "serial_stat.csv")
    with open(csv_path, "w", encoding="utf-8-sig", newline="") as f:
        w = csv.writer(f)
        w.writerow(["指标", "数值"])
        for k, label in labels.items():
            w.writerow([label, summary[k]])

    print("\n===== 统计结果 =====")
    for k, label in labels.items():
        print(f"  {label}: {summary[k]}")
    print(f"\n已输出: {stat_path}\n        {csv_path}")


def main():
    args = parse_args()
    os.makedirs(args.out, exist_ok=True)
    if args.log:
        raw_path = args.log
    else:
        if not args.port:
            print("请指定 --port 或 --log", file=sys.stderr)
            sys.exit(2)
        raw_path = collect(args.port, args.baud, args.duration, args.out)
    analyze(raw_path, args.seq_re, args.stat_re, args.out)


if __name__ == "__main__":
    main()
