"""Compile ONNX graphs into hybrid Q4/Q8 + lossless-compressed .oknn models (OKAPNN01 / OKAPNZ01).

Policy:
  - Non-OCR (YOLOv8 battle_end.oknn): Q4 group-32 quantization (with RGB stem & tiny regression heads kept in Q8/F32) + lossless zlib-9 OKAPNZ01 wrapper.
  - PP-OCR (det.oknn & rec.oknn): 100% unchanged Q8 weights + lossless zlib-9 OKAPNZ01 wrapper.
"""

from __future__ import annotations

import argparse
import math
import shutil
import struct
import zlib
from pathlib import Path

MAGIC = b"OKAPNN01"
MAGIC_Z = b"OKAPNZ01"

DTYPE_F32 = 0
DTYPE_I64 = 1

STORAGE_F32 = 0
STORAGE_F16 = 1
STORAGE_Q8_ROW = 2
STORAGE_I64 = 3
STORAGE_Q4_GROUP = 4

Q4_GROUP_SIZE = 32

OPCODES = {
    "Conv": 1,
    "ConvTranspose": 2,
    "MaxPool": 3,
    "AveragePool": 4,
    "GlobalAveragePool": 5,
    "Resize": 6,
    "MatMul": 7,
    "MatMulTransB": 8,
    "Add": 9,
    "Sub": 10,
    "Mul": 11,
    "Div": 12,
    "Pow": 13,
    "Relu": 14,
    "Sigmoid": 15,
    "HardSigmoid": 16,
    "Sqrt": 17,
    "Erf": 18,
    "ReduceMean": 19,
    "Softmax": 20,
    "Concat": 21,
    "Reshape": 22,
    "Transpose": 23,
    "Squeeze": 24,
    "Unsqueeze": 25,
    "Slice": 26,
    "Shape": 27,
    "BatchNormalization": 28,
    "Split": 29,
}


def _read_varint(buf: bytes, pos: int):
    val = 0
    shift = 0
    while True:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7


def _signed(val: int) -> int:
    return val - (1 << 64) if val >= (1 << 63) else val


def _iter_fields(buf: bytes, start: int = 0, end: int | None = None):
    if end is None:
        end = len(buf)
    pos = start
    while pos < end:
        tag, pos = _read_varint(buf, pos)
        fnum, wtype = tag >> 3, tag & 7
        if wtype == 0:
            val, pos = _read_varint(buf, pos)
            yield fnum, wtype, val
        elif wtype == 1:
            yield fnum, wtype, buf[pos : pos + 8]
            pos += 8
        elif wtype == 2:
            ln, pos = _read_varint(buf, pos)
            yield fnum, wtype, (pos, pos + ln)
            pos += ln
        elif wtype == 5:
            yield fnum, wtype, buf[pos : pos + 4]
            pos += 4
        else:
            raise ValueError(f"Unsupported protobuf wire type {wtype}")


def _f16_to_f32(bits: int) -> float:
    sign = (bits & 0x8000) << 16
    exp = (bits >> 10) & 0x1F
    mant = bits & 0x03FF
    if exp == 0:
        if mant == 0:
            return struct.unpack("<f", struct.pack("<I", sign))[0]
        while (mant & 0x0400) == 0:
            mant <<= 1
            exp -= 1
        exp += 1
        mant &= ~0x0400
    elif exp == 31:
        fbits = sign | 0x7F800000 | (mant << 13)
        return struct.unpack("<f", struct.pack("<I", fbits))[0]
    fbits = sign | ((exp + 112) << 23) | (mant << 13)
    return struct.unpack("<f", struct.pack("<I", fbits))[0]


def _parse_tensor(buf: bytes, start: int, end: int):
    dims: list[int] = []
    data_type = 0
    name = ""
    raw = b""
    fdata: list[float] = []
    idata: list[int] = []
    for fn, wt, val in _iter_fields(buf, start, end):
        if fn == 1:
            if wt == 0:
                dims.append(_signed(val))
            elif wt == 2:
                p, pe = val
                while p < pe:
                    v, p = _read_varint(buf, p)
                    dims.append(_signed(v))
        elif fn == 2:
            data_type = val
        elif fn == 4:
            if wt == 5:
                fdata.append(struct.unpack("<f", val)[0])
            elif wt == 2:
                s, e = val
                fdata.extend(struct.unpack(f"<{(e - s) // 4}f", buf[s:e]))
        elif fn in (5, 7):
            if wt == 0:
                idata.append(_signed(val))
            elif wt == 2:
                p, pe = val
                while p < pe:
                    v, p = _read_varint(buf, p)
                    idata.append(_signed(v))
        elif fn == 8:
            name = buf[val[0] : val[1]].decode("utf-8")
        elif fn == 9:
            raw = buf[val[0] : val[1]]

    if data_type == 1:
        values = list(struct.unpack(f"<{len(raw) // 4}f", raw)) if raw else fdata
        dtype = DTYPE_F32
    elif data_type == 10:
        u16 = struct.unpack(f"<{len(raw) // 2}H", raw) if raw else idata
        values = [_f16_to_f32(x) for x in u16]
        dtype = DTYPE_F32
    elif data_type in (6, 7):
        if raw:
            fmt = f"<{len(raw) // 4}i" if data_type == 6 else f"<{len(raw) // 8}q"
            values = list(struct.unpack(fmt, raw))
        else:
            values = [int(v) for v in idata]
        dtype = DTYPE_I64
    else:
        raise ValueError(f"Unsupported ONNX tensor dtype {data_type} for {name}")
    return {"name": name, "dtype": dtype, "dims": dims, "values": values}


def _parse_onnx(path: Path):
    buf = path.read_bytes()
    opset = 11
    graph_range = None
    for fn, wt, val in _iter_fields(buf):
        if fn == 8 and wt == 2:
            dom = ""
            ver = 0
            for ofn, _, oval in _iter_fields(buf, val[0], val[1]):
                if ofn == 1:
                    dom = buf[oval[0] : oval[1]].decode("utf-8")
                elif ofn == 2:
                    ver = oval
            if dom in ("", "ai.onnx"):
                opset = ver
        elif fn == 7 and wt == 2:
            graph_range = val
    if graph_range is None:
        raise ValueError(f"Missing GraphProto in {path}")

    inits: dict[str, dict] = {}
    raw_nodes: list[dict] = []
    inputs: list[str] = []
    outputs: list[str] = []
    for gfn, gwt, gval in _iter_fields(buf, graph_range[0], graph_range[1]):
        if gfn == 5 and gwt == 2:
            t = _parse_tensor(buf, gval[0], gval[1])
            inits[t["name"]] = t
        elif gfn == 11 and gwt == 2:
            for vfn, _, vval in _iter_fields(buf, gval[0], gval[1]):
                if vfn == 1:
                    inputs.append(buf[vval[0] : vval[1]].decode("utf-8"))
        elif gfn == 12 and gwt == 2:
            for vfn, _, vval in _iter_fields(buf, gval[0], gval[1]):
                if vfn == 1:
                    outputs.append(buf[vval[0] : vval[1]].decode("utf-8"))
        elif gfn == 1 and gwt == 2:
            op = ""
            n_in: list[str] = []
            n_out: list[str] = []
            attrs: dict[str, object] = {}
            for nfn, _, nval in _iter_fields(buf, gval[0], gval[1]):
                if nfn == 1:
                    n_in.append(buf[nval[0] : nval[1]].decode("utf-8"))
                elif nfn == 2:
                    n_out.append(buf[nval[0] : nval[1]].decode("utf-8"))
                elif nfn == 4:
                    op = buf[nval[0] : nval[1]].decode("utf-8")
                elif nfn == 5:
                    an = ""
                    av = None
                    ints: list[int] = []
                    floats: list[float] = []
                    for afn, awt, aval in _iter_fields(buf, nval[0], nval[1]):
                        if afn == 1:
                            an = buf[aval[0] : aval[1]].decode("utf-8")
                        elif afn == 2 and awt == 5:
                            av = struct.unpack("<f", aval)[0]
                        elif afn == 3 and awt == 0:
                            av = _signed(aval)
                        elif afn == 4 and awt == 2:
                            av = buf[aval[0] : aval[1]].decode("utf-8", errors="replace")
                        elif afn == 5 and awt == 2:
                            av = _parse_tensor(buf, aval[0], aval[1])
                        elif afn == 7:
                            if awt == 5:
                                floats.append(struct.unpack("<f", aval)[0])
                            elif awt == 2:
                                s, e = aval
                                floats.extend(struct.unpack(f"<{(e - s) // 4}f", buf[s:e]))
                        elif afn == 8:
                            if awt == 0:
                                ints.append(_signed(aval))
                            elif awt == 2:
                                p, pe = aval
                                while p < pe:
                                    v, p = _read_varint(buf, p)
                                    ints.append(_signed(v))
                    if ints:
                        av = ints
                    elif floats:
                        av = floats
                    attrs[an] = av
            raw_nodes.append({"op": op, "in": n_in, "out": n_out, "attrs": attrs})
    if len(outputs) != 1:
        raise ValueError(f"Expected 1 graph output in {path}, got {outputs}")
    actual_inputs = [x for x in inputs if x not in inits]
    if len(actual_inputs) != 1:
        raise ValueError(f"Expected 1 dynamic graph input in {path}, got {actual_inputs}")
    return opset, actual_inputs[0], outputs[0], inits, raw_nodes


def _fold_and_lower(opset: int, graph_in: str, graph_out: str, inits: dict[str, dict], raw_nodes: list[dict]):
    alias: dict[str, str] = {}

    def resolve(name: str) -> str:
        while name in alias:
            name = alias[name]
        return name

    nodes: list[dict] = []
    for n in raw_nodes:
        op = n["op"]
        if op == "Constant":
            t = n["attrs"]["value"]
            out_name = n["out"][0]
            t["name"] = out_name
            inits[out_name] = t
        elif op == "Identity":
            alias[n["out"][0]] = resolve(n["in"][0])
        else:
            nodes.append({
                "op": op,
                "in": [resolve(x) if x else "" for x in n["in"]],
                "out": list(n["out"]),
                "attrs": dict(n["attrs"]),
            })
    graph_out = resolve(graph_out)

    consumers: dict[str, int] = {}
    for n in nodes:
        for inp in n["in"]:
            if inp:
                consumers[inp] = consumers.get(inp, 0) + 1
    consumers[graph_out] = consumers.get(graph_out, 0) + 1

    fused: list[dict] = []
    i = 0
    while i < len(nodes):
        cur = nodes[i]
        if (
            cur["op"] == "Conv"
            and i + 1 < len(nodes)
            and nodes[i + 1]["op"] == "BatchNormalization"
            and nodes[i + 1]["in"][0] == cur["out"][0]
            and consumers.get(cur["out"][0], 0) == 1
        ):
            bn = nodes[i + 1]
            if all(x in inits for x in (cur["in"][1], *bn["in"][1:5])) and (
                len(cur["in"]) < 3 or cur["in"][2] in inits
            ):
                w = inits[cur["in"][1]]
                c_out = w["dims"][0]
                gamma = inits[bn["in"][1]]["values"]
                beta = inits[bn["in"][2]]["values"]
                mean = inits[bn["in"][3]]["values"]
                var = inits[bn["in"][4]]["values"]
                eps = float(bn["attrs"].get("epsilon", 1e-5))
                scale = [gamma[c] / math.sqrt(var[c] + eps) for c in range(c_out)]
                stride = len(w["values"]) // c_out
                w_new = list(w["values"])
                for c in range(c_out):
                    s = scale[c]
                    base = c * stride
                    for k in range(stride):
                        w_new[base + k] = w_new[base + k] * s
                b_old = inits[cur["in"][2]]["values"] if len(cur["in"]) >= 3 and cur["in"][2] else [0.0] * c_out
                b_new = [(b_old[c] - mean[c]) * scale[c] + beta[c] for c in range(c_out)]
                w_name = cur["in"][1] + ".bn_fused_w"
                b_name = bn["out"][0] + ".bn_fused_b"
                inits[w_name] = {"name": w_name, "dtype": DTYPE_F32, "dims": list(w["dims"]), "values": w_new}
                inits[b_name] = {"name": b_name, "dtype": DTYPE_F32, "dims": [c_out], "values": b_new}
                fused.append({
                    "op": "Conv",
                    "in": [cur["in"][0], w_name, b_name],
                    "out": list(bn["out"]),
                    "attrs": dict(cur["attrs"]),
                })
                i += 2
                continue
        fused.append(cur)
        i += 1
    nodes = fused

    synth_counter = 0

    def add_i64_const(vals: list[int], name_prefix: str) -> str:
        nonlocal synth_counter
        synth_counter += 1
        cname = f"__const_{name_prefix}_{synth_counter}"
        inits[cname] = {"name": cname, "dtype": DTYPE_I64, "dims": [len(vals)], "values": [int(v) for v in vals]}
        return cname

    canon_nodes: list[dict] = []
    for n in nodes:
        op = n["op"]
        if op not in OPCODES:
            raise ValueError(f"Unsupported ONNX operator: {op}")
        attrs = n["attrs"]
        ins = list(n["in"])
        outs = list(n["out"])
        ints: list[int] = []
        floats: list[float] = []

        if op == "Conv":
            group = int(attrs.get("group", 1))
            auto_pad = 1 if attrs.get("auto_pad", "NOTSET") == "SAME_UPPER" else 0
            strides = list(attrs.get("strides") or [1, 1])
            dils = list(attrs.get("dilations") or [1, 1])
            pads = list(attrs.get("pads") or [0, 0, 0, 0])
            ints = [group, auto_pad, strides[0], strides[1], dils[0], dils[1], *pads]
        elif op == "ConvTranspose":
            group = int(attrs.get("group", 1))
            strides = list(attrs.get("strides") or [1, 1])
            dils = list(attrs.get("dilations") or [1, 1])
            pads = list(attrs.get("pads") or [0, 0, 0, 0])
            ints = [group, strides[0], strides[1], dils[0], dils[1], *pads]
        elif op == "MaxPool":
            auto_pad = 1 if attrs.get("auto_pad", "NOTSET") == "SAME_UPPER" else 0
            ceil_mode = int(attrs.get("ceil_mode", 0))
            k = list(attrs.get("kernel_shape") or [2, 2])
            s = list(attrs.get("strides") or [1, 1])
            p = list(attrs.get("pads") or [0, 0, 0, 0])
            ints = [auto_pad, ceil_mode, k[0], k[1], s[0], s[1], *p]
        elif op == "AveragePool":
            cip = int(attrs.get("count_include_pad", 0))
            ceil_mode = int(attrs.get("ceil_mode", 0))
            k = list(attrs.get("kernel_shape") or [2, 2])
            s = list(attrs.get("strides") or [1, 1])
            p = list(attrs.get("pads") or [0, 0, 0, 0])
            ints = [cip, ceil_mode, k[0], k[1], s[0], s[1], *p]
        elif op == "HardSigmoid":
            floats = [float(attrs.get("alpha", 0.2)), float(attrs.get("beta", 0.5))]
        elif op == "ReduceMean":
            keepdims = int(attrs.get("keepdims", 1))
            axes = [int(a) for a in (attrs.get("axes") or [])]
            ints = [keepdims, *axes]
        elif op == "Softmax":
            ints = [int(attrs.get("axis", -1))]
        elif op == "Concat":
            ints = [int(attrs.get("axis", 0))]
        elif op == "Reshape":
            ints = [int(attrs.get("allowzero", 0))]
        elif op == "Transpose":
            ints = [int(p) for p in (attrs.get("perm") or [])]
        elif op in ("Squeeze", "Unsqueeze"):
            ints = [int(a) for a in (attrs.get("axes") or [])]
        elif op == "Slice":
            if len(ins) == 1:
                starts = [int(x) for x in attrs["starts"]]
                ends = [int(x) for x in attrs["ends"]]
                axes = [int(x) for x in attrs.get("axes", list(range(len(starts))))]
                ins = [ins[0], add_i64_const(starts, "starts"), add_i64_const(ends, "ends"), add_i64_const(axes, "axes")]
        elif op == "Split":
            axis = int(attrs.get("axis", 0))
            if len(ins) >= 2 and ins[1] and ins[1] in inits:
                split_sizes = [int(v) for v in inits[ins[1]]["values"]]
                ints = [axis, *split_sizes]
                ins = [ins[0]]
            elif "split" in attrs and attrs["split"]:
                ints = [axis, *[int(v) for v in attrs["split"]]]
                ins = [ins[0]]
            else:
                ints = [axis]
        elif op == "Resize":
            if attrs.get("mode", "nearest") != "nearest":
                raise ValueError(f"Unsupported Resize mode: {attrs.get('mode')}")
        elif op == "BatchNormalization":
            floats = [float(attrs.get("epsilon", 1e-5))]
        elif op == "MatMul":
            rhs = ins[1]
            if rhs in inits and len(inits[rhs]["dims"]) == 2 and inits[rhs]["dtype"] == DTYPE_F32:
                k_dim, n_dim = inits[rhs]["dims"]
                vals = inits[rhs]["values"]
                transposed = [0.0] * (n_dim * k_dim)
                for r in range(k_dim):
                    row_off = r * n_dim
                    for c in range(n_dim):
                        transposed[c * k_dim + r] = vals[row_off + c]
                t_name = f"{rhs}.T.{outs[0]}"
                inits[t_name] = {"name": t_name, "dtype": DTYPE_F32, "dims": [n_dim, k_dim], "values": transposed}
                op = "MatMulTransB"
                ins = [ins[0], t_name]

        canon_nodes.append({
            "opcode": OPCODES[op],
            "op": op,
            "in": ins,
            "out": outs,
            "ints": ints,
            "floats": floats,
        })

    used_names: set[str] = {graph_in, graph_out}
    q8_candidates: dict[str, tuple[int, int]] = {}
    for n in canon_nodes:
        for inp in n["in"]:
            if inp:
                used_names.add(inp)
        for out in n["out"]:
            used_names.add(out)
        if n["op"] == "Conv" and n["ints"][0] == 1:
            w = inits.get(n["in"][1])
            if w and w["dtype"] == DTYPE_F32 and len(w["values"]) >= 512 and len(w["dims"]) == 4:
                rows = w["dims"][0]
                q8_candidates[n["in"][1]] = (rows, len(w["values"]) // rows)
        elif n["op"] == "MatMulTransB":
            w = inits.get(n["in"][1])
            if w and w["dtype"] == DTYPE_F32 and len(w["values"]) >= 512 and len(w["dims"]) == 2:
                rows, cols = w["dims"]
                q8_candidates[n["in"][1]] = (rows, cols)

    tensor_ids: dict[str, int] = {}

    def tid(name: str) -> int:
        if name not in tensor_ids:
            tensor_ids[name] = len(tensor_ids)
        return tensor_ids[name]

    tid(graph_in)
    used_inits = [inits[name] for name in sorted(inits) if name in used_names]
    for t in used_inits:
        tid(t["name"])
    for n in canon_nodes:
        for name in n["in"]:
            if name:
                tid(name)
        for name in n["out"]:
            tid(name)

    num_tensors = len(tensor_ids)
    last_use = [-1] * num_tensors
    init_set = {t["name"] for t in used_inits}
    for idx, n in enumerate(canon_nodes):
        for name in n["in"]:
            if name and name != graph_in and name not in init_set:
                last_use[tid(name)] = idx
    last_use[tid(graph_out)] = -1

    return {
        "input_id": tid(graph_in),
        "output_id": tid(graph_out),
        "num_tensors": num_tensors,
        "last_use": last_use,
        "inits": [(tid(t["name"]), t, q8_candidates.get(t["name"])) for t in used_inits],
        "nodes": [
            {
                "opcode": n["opcode"],
                "in": [tid(x) if x else -1 for x in n["in"]],
                "out": [tid(x) for x in n["out"]],
                "ints": n["ints"],
                "floats": n["floats"],
            }
            for n in canon_nodes
        ],
    }


def _pack_q4_group(vals: list[float], rows: int, cols: int) -> bytes:
    groups_per_row = (cols + Q4_GROUP_SIZE - 1) // Q4_GROUP_SIZE
    total_groups = rows * groups_per_row
    scales_u16 = bytearray(total_groups * 2)
    packed_u8 = bytearray(total_groups * 16)
    g_idx = 0
    for r in range(rows):
        row_base = r * cols
        for g in range(groups_per_row):
            c0 = g * Q4_GROUP_SIZE
            c1 = min(cols, c0 + Q4_GROUP_SIZE)
            blk = vals[row_base + c0 : row_base + c1]
            v_min = min(blk) if blk else 0.0
            v_max = max(blk) if blk else 0.0
            s = max(abs(v_min) / 8.0, abs(v_max) / 7.0)
            if s <= 1e-12:
                struct.pack_into("<H", scales_u16, g_idx * 2, 0)
                p_off = g_idx * 16
                for j in range(16):
                    packed_u8[p_off + j] = 0x88
            else:
                s_bytes = struct.pack("<e", min(s, 65504.0))
                s_u16 = struct.unpack("<H", s_bytes)[0]
                s_f32 = _f16_to_f32(s_u16)
                struct.pack_into("<H", scales_u16, g_idx * 2, s_u16)
                inv = (1.0 / s_f32) if s_f32 > 0.0 else 0.0
                nibs = [8] * 32
                for k, v in enumerate(blk):
                    qv = int(round(v * inv))
                    if qv < -8:
                        qv = -8
                    elif qv > 7:
                        qv = 7
                    nibs[k] = qv + 8
                p_off = g_idx * 16
                for j in range(16):
                    packed_u8[p_off + j] = (nibs[2 * j] & 0x0F) | ((nibs[2 * j + 1] & 0x0F) << 4)
            g_idx += 1
    return struct.pack("<II", rows, cols) + bytes(scales_u16) + bytes(packed_u8)


def _pack_model(compiled: dict, quant: str = "q8") -> bytes:
    parts = [
        struct.pack(
            "<8sIIII",
            MAGIC,
            compiled["num_tensors"],
            compiled["input_id"],
            compiled["output_id"],
            len(compiled["nodes"]),
        ),
        struct.pack("<I", len(compiled["inits"])),
    ]
    for t_id, t, q_shape in compiled["inits"]:
        dtype = t["dtype"]
        dims = t["dims"]
        vals = t["values"]
        if dtype == DTYPE_I64:
            storage = STORAGE_I64
            payload = struct.pack(f"<{len(vals)}q", *vals) if vals else b""
        elif q_shape is not None:
            rows, cols = q_shape
            is_rgb_stem_or_tiny_head = (len(vals) < 8192) or (len(dims) == 4 and dims[1] == 3)
            if quant == "q4" and not is_rgb_stem_or_tiny_head:
                storage = STORAGE_Q4_GROUP
                payload = _pack_q4_group(vals, rows, cols)
            else:
                storage = STORAGE_Q8_ROW
                scales: list[float] = []
                qbytes = bytearray(rows * cols)
                for r in range(rows):
                    off = r * cols
                    row = vals[off : off + cols]
                    m = max((abs(v) for v in row), default=0.0)
                    if m == 0.0:
                        scales.append(0.0)
                    else:
                        s = m / 127.0
                        scales.append(s)
                        inv = 1.0 / s
                        for c in range(cols):
                            qv = int(round(row[c] * inv))
                            if qv > 127:
                                qv = 127
                            elif qv < -127:
                                qv = -127
                            qbytes[off + c] = qv & 0xFF
                payload = struct.pack("<II", rows, cols) + struct.pack(f"<{rows}f", *scales) + bytes(qbytes)
        else:
            storage = STORAGE_F32
            payload = struct.pack(f"<{len(vals)}f", *vals) if vals else b""
        parts.append(struct.pack("<IBBBB", t_id, dtype, storage, len(dims), 0))
        if dims:
            parts.append(struct.pack(f"<{len(dims)}q", *dims))
        parts.append(payload)

    parts.append(struct.pack(f"<{compiled['num_tensors']}i", *compiled["last_use"]))
    for n in compiled["nodes"]:
        parts.append(
            struct.pack(
                "<BBBBB",
                n["opcode"],
                len(n["in"]),
                len(n["out"]),
                len(n["ints"]),
                len(n["floats"]),
            )
        )
        if n["in"]:
            parts.append(struct.pack(f"<{len(n['in'])}i", *n["in"]))
        if n["out"]:
            parts.append(struct.pack(f"<{len(n['out'])}I", *n["out"]))
        if n["ints"]:
            parts.append(struct.pack(f"<{len(n['ints'])}q", *n["ints"]))
        if n["floats"]:
            parts.append(struct.pack(f"<{len(n['floats'])}f", *n["floats"]))
    return b"".join(parts)


def wrap_lossless_okapnz(raw_blob: bytes) -> bytes:
    if raw_blob[:8] == MAGIC_Z:
        raw_blob = zlib.decompress(raw_blob[12:])
    if raw_blob[:8] != MAGIC:
        raise ValueError("Expected OKAPNN01 raw model buffer")
    comp = zlib.compress(raw_blob, level=9)
    return struct.pack("<8sI", MAGIC_Z, len(raw_blob)) + comp


def _atomic_write(dst: Path, blob: bytes) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if not (dst.is_file() and dst.read_bytes() == blob):
        tmp = dst.with_suffix(dst.suffix + ".tmp")
        tmp.write_bytes(blob)
        tmp.replace(dst)


def compile_model(onnx_path: Path, oknn_path: Path, quant: str = "q8", compress: bool = True) -> int:
    opset, graph_in, graph_out, inits, raw_nodes = _parse_onnx(onnx_path)
    compiled = _fold_and_lower(opset, graph_in, graph_out, inits, raw_nodes)
    blob = _pack_model(compiled, quant=quant)
    if compress:
        blob = wrap_lossless_okapnz(blob)
    _atomic_write(oknn_path, blob)
    return len(blob)


def prepare_all_models(ef_root: Path, okap_root: Path, out_dir: Path) -> dict[str, int]:
    out_dir.mkdir(parents=True, exist_ok=True)
    summary: dict[str, int] = {}

    # 1. Non-OCR (YOLOv8 battle_end.oknn): Q4 group-32 quantization + lossless OKAPNZ01
    yolo_onnx = ef_root / "assets" / "models" / "yolo" / "best.onnx"
    yolo_oknn = out_dir / "battle_end.oknn"
    summary["battle_end.oknn"] = compile_model(yolo_onnx, yolo_oknn, quant="q4", compress=True)

    # 2. PP-OCR (det.oknn & rec.oknn): 100% unchanged Q8 weights + lossless OKAPNZ01 disk compression
    okap_ocr_dir = okap_root / "build" / "ocr"
    if (okap_ocr_dir / "det.oknn").is_file() and (okap_ocr_dir / "rec.oknn").is_file():
        for fname in ("det.oknn", "rec.oknn"):
            raw_q8 = (okap_ocr_dir / fname).read_bytes()
            wrapped = wrap_lossless_okapnz(raw_q8)
            dst = out_dir / fname
            _atomic_write(dst, wrapped)
            summary[fname] = len(wrapped)
        dict_src = okap_ocr_dir / "ppocrv6_dict.txt"
        dict_dst = out_dir / "ppocrv6_dict.txt"
        shutil.copy2(dict_src, dict_dst)
        summary["ppocrv6_dict.txt"] = dict_dst.stat().st_size
    else:
        ppocr_dir = ef_root / ".venv" / "Lib" / "site-packages" / "onnxocr" / "models" / "ppocrv5"
        summary["det.oknn"] = compile_model(ppocr_dir / "det" / "det.onnx", out_dir / "det.oknn", quant="q8", compress=True)
        summary["rec.oknn"] = compile_model(ppocr_dir / "rec" / "rec.onnx", out_dir / "rec.oknn", quant="q8", compress=True)
        shutil.copy2(ppocr_dir / "ppocrv5_dict.txt", out_dir / "ppocrv6_dict.txt")
        summary["ppocrv6_dict.txt"] = (out_dir / "ppocrv6_dict.txt").stat().st_size

    return summary


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--ef-root", type=Path, default=Path(r"D:\items\project\github_project\ok-end-field-okscript3-skin"))
    cli.add_argument("--okap-root", type=Path, default=Path(r"D:\items\project\github_project\ok-ap-lite"))
    cli.add_argument("--out-dir", type=Path, default=Path(r"D:\items\project\github_project\ok-ef-lite\dist\models"))
    cli.add_argument("--input", type=Path, default=None)
    cli.add_argument("--output", type=Path, default=None)
    cli.add_argument("--quant", choices=("q8", "q4"), default="q8")
    cli.add_argument("--no-compress", action="store_true")
    args = cli.parse_args()

    if args.input and args.output:
        sz = compile_model(args.input.resolve(), args.output.resolve(), quant=args.quant, compress=not args.no_compress)
        print(f"Compiled {args.input.name} -> {args.output.name} ({sz:,} bytes, quant={args.quant})")
    else:
        res = prepare_all_models(args.ef_root.resolve(), args.okap_root.resolve(), args.out_dir.resolve())
        for k, v in res.items():
            print(f"  {k}: {v:,} bytes ({v / (1024 * 1024):.2f} MiB)")
