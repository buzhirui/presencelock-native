#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""漏检留样回放学习：用留样原图重新推理，校准 YOLO 置信度与 Haar 严格度。

不重新训练权重、不引入 PyTorch；保持「YOLO + 任一辅助检测器同时命中」的判定规则，
只在候选阈值网格中搜索召回率最高、误报最少的一组参数。
"""

import copy
import json
import os
import tkinter as tk
from tkinter import messagebox, ttk

import cv2
import numpy as np
from PIL import Image, ImageTk

from presence_lock import PersonDetector, YOLO_SIZE, YOLO_PERSON_CLASS

REVIEWS_FILE = "reviews.json"
YOLO_CANDIDATES = [0.20, 0.25, 0.30, 0.35, 0.40, 0.45, 0.50, 0.55, 0.60]
NEIGHBOR_CANDIDATES = [1, 2, 3, 4]


def load_reviews(sample_dir: str) -> dict:
    path = os.path.join(sample_dir, REVIEWS_FILE)
    try:
        if os.path.isfile(path):
            with open(path, encoding="utf-8") as f:
                data = json.load(f)
            if isinstance(data, dict):
                return data
    except Exception:
        pass
    return {}


def save_reviews(sample_dir: str, reviews: dict) -> None:
    os.makedirs(sample_dir, exist_ok=True)
    path = os.path.join(sample_dir, REVIEWS_FILE)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(reviews, f, ensure_ascii=False, indent=2)
    os.replace(tmp, path)


def read_samples(sample_dir: str, input_window: float = 2.0) -> list:
    """读取 samples.jsonl 与复核标注，返回 [(path, meta, label), ...]。"""
    jsonl = os.path.join(sample_dir, "samples.jsonl")
    if not os.path.isfile(jsonl):
        return []
    reviews = load_reviews(sample_dir)
    items = []
    try:
        with open(jsonl, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line:
                    continue
                try:
                    meta = json.loads(line)
                except ValueError:
                    continue
                raw = meta.get("raw")
                if not raw:
                    continue
                path = os.path.join(sample_dir, raw)
                if not os.path.isfile(path):
                    continue
                label = reviews.get(raw)
                if label not in ("positive", "negative", "excluded"):
                    idle = float(meta.get("last_input_sec", 9999))
                    label = "positive" if idle <= input_window else "negative"
                items.append((path, meta, label))
    except OSError:
        return []
    return items


def sample_stats(sample_dir: str, input_window: float = 2.0) -> dict:
    items = read_samples(sample_dir, input_window)
    return {
        "total": len(items),
        "positive": sum(1 for _, _, l in items if l == "positive"),
        "negative": sum(1 for _, _, l in items if l == "negative"),
        "excluded": sum(1 for _, _, l in items if l == "excluded"),
        "last_time": items[-1][1].get("time", "") if items else "",
    }


def _yolo_candidates(detector: PersonDetector, frame_bgr):
    """以低置信度跑一次 YOLO，缓存所有候选框与分数。"""
    d = next((x for x in detector.detectors if x["key"] == "YOLO" and x["yolo"] is not None), None)
    if d is None or not d["enabled"]:
        return []
    h, w = frame_bgr.shape[:2]
    blob = cv2.dnn.blobFromImage(frame_bgr, 1 / 255.0, (YOLO_SIZE, YOLO_SIZE),
                                 swapRB=True, crop=False)
    d["yolo"].setInput(blob)
    out = d["yolo"].forward()[0]
    if out.shape[0] > out.shape[1]:
        out = out.T
    cx, cy, bw, bh = out[:4]
    conf = out[4 + YOLO_PERSON_CLASS]
    keep = np.where(conf >= 0.15)[0]
    sx, sy = w / YOLO_SIZE, h / YOLO_SIZE
    cand, confs = [], []
    for i in keep:
        x1 = (cx[i] - bw[i] / 2) * sx
        y1 = (cy[i] - bh[i] / 2) * sy
        cand.append([float(x1), float(y1), float(bw[i] * sx), float(bh[i] * sy)])
        confs.append(float(conf[i]))
    if not cand:
        return []
    return cand, confs


def _legacy_boxes(detector: PersonDetector, frame_bgr, gray, neighbors: int, flags: dict):
    """指定 Haar 严格度下跑一次辅助检测器，返回 [(box, score), ...]。"""
    h, w = frame_bgr.shape[:2]
    result = []
    for d in detector.detectors:
        key = d["key"]
        if key == "YOLO" or not d["enabled"] or not flags.get(key, False):
            continue
        if d["clf"] is not None:
            rects = d["clf"].detectMultiScale(
                gray,
                scaleFactor=detector.scale_factor,
                minNeighbors=max(1, int(round(neighbors * d["weight"]))),
                minSize=(max(36, int(w * 0.08)), max(36, int(h * 0.08))),
            )
            for (x, y, rw, rh) in rects:
                result.append(((int(x), int(y), int(rw), int(rh), key), 1.0))
        elif d["hog"] is not None:
            rects, scores = d["hog"].detectMultiScale(
                frame_bgr, hitThreshold=0.8, winStride=(8, 8),
                padding=(8, 8), scale=1.05, groupThreshold=2,
            )
            for (x, y, rw, rh), score in zip(rects, scores):
                ratio = rh / max(1, rw)
                if 1.3 <= ratio <= 3.5 and rh >= h * 0.25:
                    result.append(((int(x), int(y), int(rw), int(rh), key), float(score)))
    return result


def learn_from_samples(sample_dir: str, current_yolo_conf: float,
                       current_min_neighbors: int, detectors_flags: dict,
                       input_window: float = 2.0,
                       progress_cb=None, cancel_check=None) -> dict:
    """回放留样原图，搜索最优阈值组合。返回结果字典，不改动 config.json。"""
    items = read_samples(sample_dir, input_window)
    usable = [(p, m, l) for p, m, l in items if l in ("positive", "negative")]
    if not usable:
        return {"ok": False, "reason": "没有可用于学习的留样（positive/negative）",
                "total": len(items)}

    detector = PersonDetector(
        min_neighbors=current_min_neighbors,
        yolo_conf=0.15,
        use_hog=bool(detectors_flags.get("BODY")),
    )
    flags = {d["key"]: bool(detectors_flags.get(d["key"], d["enabled"]))
             for d in detector.detectors}
    for d in detector.detectors:
        d["enabled"] = flags.get(d["key"], False) and (
            d["key"] != "YOLO" or d["yolo"] is not None)

    legacy_flags = {k: flags.get(k, False) for k in ("FACE", "PROFILE", "UPPER", "BODY")}
    yolo_on = flags.get("YOLO", False)

    current_combo = (round(float(current_yolo_conf), 2), int(current_min_neighbors))
    conf_grid = sorted(set(YOLO_CANDIDATES + [current_combo[0]]))
    nb_grid = sorted(set(NEIGHBOR_CANDIDATES + [current_combo[1]]))
    combos = [(yc, nb) for yc in conf_grid for nb in nb_grid]
    hits = {c: {"positive": 0, "negative": 0} for c in combos}

    for idx, (path, meta, label) in enumerate(usable):
        if cancel_check and cancel_check():
            return {"ok": False, "reason": "已取消学习"}
        frame = cv2.imread(path)
        if frame is None:
            continue
        if frame.shape[1] != 640 or frame.shape[0] != 480:
            frame = cv2.resize(frame, (640, 480))
        gray = cv2.equalizeHist(cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY))
        yolo_raw = _yolo_candidates(detector, frame)
        legacy_by_nb = {nb: _legacy_boxes(detector, frame, gray, nb, legacy_flags)
                        for nb in nb_grid}

        for yc, nb in combos:
            counts = {}
            boxes = []
            if yolo_on and yolo_raw:
                cand, confs = yolo_raw
                keep = np.where(np.array(confs) >= yc)[0]
                if len(keep):
                    idxs = cv2.dnn.NMSBoxes([cand[i] for i in keep],
                                            [confs[i] for i in keep], yc, 0.45)
                    for j in np.array(idxs).flatten() if idxs is not None else []:
                        i = int(keep[j])
                        x1, y1, rw, rh = cand[i]
                        boxes.append((int(round(x1)), int(round(y1)),
                                      int(round(rw)), int(round(rh)), "YOLO"))
            counts["YOLO"] = len(boxes)
            leg = legacy_by_nb.get(nb, legacy_by_nb[nb_grid[-1]])
            for b, _ in leg:
                boxes.append(b)
            for k in legacy_flags:
                counts[k] = sum(1 for b in boxes if b[4] == k)
            person, _, _ = detector.judge(counts)
            if person:
                hits[(yc, nb)][label] += 1
        if progress_cb:
            progress_cb(idx + 1, len(usable))

    pos = sum(1 for _, _, l in usable if l == "positive")
    neg = sum(1 for _, _, l in usable if l == "negative")

    def score(combo):
        h = hits[combo]
        recall = h["positive"] / max(1, pos)
        fp_rate = h["negative"] / max(1, neg) if neg else 0.0
        # 无负样本时，轻微惩罚过度下调阈值，避免盲目放宽
        conservative = 0.0 if neg else 0.02 * max(0, (current_yolo_conf - combo[0]) / 0.05)
        change = abs(combo[0] - current_yolo_conf) * 0.01 + abs(combo[1] - current_min_neighbors) * 0.002
        return recall - 0.6 * fp_rate - conservative - change, recall, h["negative"]

    best = max(combos, key=lambda c: score(c)[0])
    _, best_recall, best_fp = score(best)
    cur = hits.get(current_combo, {"positive": 0, "negative": 0})
    cur_recall = cur["positive"] / max(1, pos)
    cur_fp = cur["negative"]

    return {
        "ok": True,
        "total": len(usable),
        "positive": pos,
        "negative": neg,
        "current": {
            "yolo_conf": round(current_yolo_conf, 2),
            "min_neighbors": int(current_min_neighbors),
            "recall": cur_recall,
            "fp": cur_fp,
        },
        "recommend": {
            "yolo_conf": best[0],
            "min_neighbors": best[1],
            "recall": best_recall,
            "fp": best_fp,
        },
    }


def review_samples(sample_dir: str, parent=None, input_window: float = 2.0) -> None:
    """复核留样：逐张标注为漏检正样本 / 确认无人负样本 / 剔除。"""
    items = read_samples(sample_dir, input_window)
    if not items:
        messagebox.showinfo("复核样本", "暂无留样可复核。", parent=parent)
        return

    reviews = load_reviews(sample_dir)
    win = tk.Toplevel(parent)
    win.title("复核漏检留样")
    win.geometry("720x520")
    win.minsize(620, 460)
    win.transient(parent)
    win.grab_set()

    top = ttk.Frame(win, padding=(12, 8))
    top.pack(fill="x")
    ttk.Label(top, text="键鼠有动作时留样默认视为「漏检正样本」；可把误留样标为「确认无人」或剔除。",
              font=("Microsoft YaHei UI", 9)).pack(anchor="w")

    split = ttk.Frame(win, padding=(12, 0))
    split.pack(fill="both", expand=True)
    left = ttk.Frame(split)
    left.pack(side="left", fill="y")
    listbox = tk.Listbox(left, width=38, font=("Microsoft YaHei UI", 9))
    listbox.pack(side="left", fill="y")
    sb = ttk.Scrollbar(left, orient="vertical", command=listbox.yview)
    sb.pack(side="right", fill="y")
    listbox.config(yscrollcommand=sb.set)

    right = ttk.Frame(split, padding=(12, 0))
    right.pack(side="left", fill="both", expand=True)
    img_label = tk.Label(right, text="选择一条留样", bg="#f1f3f6")
    img_label.pack(fill="both", expand=True)
    meta_label = ttk.Label(right, text="", font=("Microsoft YaHei UI", 9),
                           foreground="#555555", wraplength=320, justify="left")
    meta_label.pack(anchor="w", pady=(8, 0))

    def refresh_list():
        listbox.delete(0, "end")
        for path, meta, label in items:
            tag = {"positive": "漏检正样本", "negative": "确认无人", "excluded": "已剔除"}[label]
            listbox.insert("end", f"{meta.get('time', '')}  [{tag}]  {os.path.basename(path)}")

    def on_select(_=None):
        sel = listbox.curselection()
        if not sel:
            return
        path, meta, label = items[sel[0]]
        try:
            im = Image.open(path)
            im.thumbnail((340, 260))
            photo = ImageTk.PhotoImage(im)
            img_label.config(image=photo, text="")
            img_label.image = photo
        except Exception:
            img_label.config(image="", text="无法预览该图片")
        meta_label.config(text=(
            f"文件：{os.path.basename(path)}\n"
            f"时间：{meta.get('time', '')}  ·  键鼠空闲 {meta.get('last_input_sec', '?')}s\n"
            f"记录判定：{meta.get('gate', '')}  ·  当前标注：{label}"
        ))

    def mark(label):
        sel = listbox.curselection()
        if not sel:
            return
        path, meta, _ = items[sel[0]]
        raw = os.path.basename(path)
        if label == "positive":
            reviews.pop(raw, None)
        else:
            reviews[raw] = label
        save_reviews(sample_dir, reviews)
        items[sel[0]] = (path, meta, label)
        refresh_list()
        listbox.selection_set(sel[0])
        on_select()

    bar = ttk.Frame(win, padding=(12, 10))
    bar.pack(fill="x")
    ttk.Button(bar, text="标为漏检正样本", command=lambda: mark("positive")).pack(side="left", padx=4)
    ttk.Button(bar, text="标为确认无人（负样本）", command=lambda: mark("negative")).pack(side="left", padx=4)
    ttk.Button(bar, text="剔除", command=lambda: mark("excluded")).pack(side="left", padx=4)
    ttk.Button(bar, text="完成", command=win.destroy).pack(side="right", padx=4)

    refresh_list()
    listbox.bind("<<ListboxSelect>>", on_select)
    if items:
        listbox.selection_set(0)
        on_select()
