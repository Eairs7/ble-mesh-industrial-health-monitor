# -*- coding: utf-8 -*-
"""网关上云验证脚本：订阅云端话题，把网关发来的数据打印出来。
用法：python mqtt.py （看到数据后按 Ctrl+C 退出）
"""
import json
import time
import paho.mqtt.client as mqtt

BROKER = "broker.emqx.io"
PORT = 1883
TOPIC = "bishi/health/001"


# 连上服务器时自动订阅话题
def on_connect(client, userdata, flags, rc):
    if rc == 0:
        print("[OK] 已连接云端，正在订阅话题:", TOPIC)
        client.subscribe(TOPIC)
    else:
        print("[ERR] 连接失败，返回码:", rc)


# 收到消息时打印
def on_message(client, userdata, msg):
    raw = msg.payload.decode("utf-8", errors="ignore")
    print("\n" + "=" * 46)
    print("[收到云端数据] topic =", msg.topic)
    try:
        d = json.loads(raw)
        status_text = {0: "正常", 1: "预警", 2: "异常"}.get(d.get("status"), "未知")
        print("  状态 :", status_text, "(%s)" % d.get("status"))
        print("  RMS  :", d.get("rms"), "g")
        print("  峰值 :", d.get("peak"), "g")
        print("  温度 :", d.get("temp"), "C")
    except Exception:
        print("  原始:", raw)


client = mqtt.Client()
client.on_connect = on_connect
client.on_message = on_message
client.connect(BROKER, PORT, 60)
print("[INFO] 等待网关上报数据... （Ctrl+C 退出）")
client.loop_forever()
