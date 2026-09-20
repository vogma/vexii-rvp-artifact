"""Minimal TFLite flatbuffer reader — no TensorFlow/flatbuffers dependency.

Parses exactly the subset of the TFLite schema needed to export the MLPerf
Tiny KWS reference model (kws_ref_model.tflite): tensors with int8/int32
data, per-tensor/per-channel quantization, and the builtin options of
CONV_2D / DEPTHWISE_CONV_2D / AVERAGE_POOL_2D / FULLY_CONNECTED / SOFTMAX /
RESHAPE / QUANTIZE / DEQUANTIZE.

Flatbuffer wire format (little-endian):
  - root uoffset32 at byte 0 -> Model table
  - table: int32 soffset at table_pos; vtable_pos = table_pos - soffset
    vtable: u16 vtable_bytes, u16 table_bytes, then u16 field offsets
    (relative to table_pos), indexed by schema field id
  - vectors/strings/tables are referenced by uoffset32 relative to the
    field position
Field ids below follow the official schema.fbs declaration order.
"""

import struct


class _Buf:
    def __init__(self, data):
        self.d = data

    def u8(self, p):
        return self.d[p]

    def i8(self, p):
        return struct.unpack_from("<b", self.d, p)[0]

    def u16(self, p):
        return struct.unpack_from("<H", self.d, p)[0]

    def i32(self, p):
        return struct.unpack_from("<i", self.d, p)[0]

    def u32(self, p):
        return struct.unpack_from("<I", self.d, p)[0]

    def i64(self, p):
        return struct.unpack_from("<q", self.d, p)[0]

    def f32(self, p):
        return struct.unpack_from("<f", self.d, p)[0]


class _Table:
    def __init__(self, buf, pos):
        self.b = buf
        self.pos = pos
        vt = pos - buf.i32(pos)
        self.vt = vt
        self.nfields = (buf.u16(vt) - 4) // 2

    def _field_off(self, fid):
        """Absolute position of field fid, or None if absent/defaulted."""
        if fid >= self.nfields:
            return None
        rel = self.b.u16(self.vt + 4 + 2 * fid)
        return self.pos + rel if rel != 0 else None

    def scalar(self, fid, reader, default=0):
        off = self._field_off(fid)
        return default if off is None else reader(off)

    def i32f(self, fid, default=0):
        return self.scalar(fid, self.b.i32, default)

    def i8f(self, fid, default=0):
        return self.scalar(fid, self.b.i8, default)

    def u32f(self, fid, default=0):
        return self.scalar(fid, self.b.u32, default)

    def f32f(self, fid, default=0.0):
        return self.scalar(fid, self.b.f32, default)

    def indirect(self, fid):
        """Position of a sub-object (table/vector/string), or None."""
        off = self._field_off(fid)
        if off is None:
            return None
        return off + self.b.u32(off)

    def string(self, fid):
        p = self.indirect(fid)
        if p is None:
            return None
        n = self.b.u32(p)
        return self.b.d[p + 4 : p + 4 + n].decode("utf-8")

    def vector(self, fid, elem_size):
        """(elements_pos, length) of a vector, or (None, 0)."""
        p = self.indirect(fid)
        if p is None:
            return None, 0
        return p + 4, self.b.u32(p)

    def vec_i32(self, fid):
        p, n = self.vector(fid, 4)
        return [] if p is None else [self.b.i32(p + 4 * i) for i in range(n)]

    def vec_f32(self, fid):
        p, n = self.vector(fid, 4)
        return [] if p is None else [self.b.f32(p + 4 * i) for i in range(n)]

    def vec_i64(self, fid):
        p, n = self.vector(fid, 8)
        return [] if p is None else [self.b.i64(p + 8 * i) for i in range(n)]

    def vec_u8_bytes(self, fid):
        p, n = self.vector(fid, 1)
        return b"" if p is None else bytes(self.b.d[p : p + n])

    def vec_tables(self, fid):
        p, n = self.vector(fid, 4)
        if p is None:
            return []
        return [_Table(self.b, p + 4 * i + self.b.u32(p + 4 * i)) for i in range(n)]


# TensorType enum (schema.fbs)
TENSOR_TYPE = {0: "float32", 1: "float16", 2: "int32", 3: "uint8", 9: "int8", 4: "int64"}

# BuiltinOperator codes used by this model family
BUILTIN_OP = {
    0: "ADD",
    1: "AVERAGE_POOL_2D",
    3: "CONV_2D",
    4: "DEPTHWISE_CONV_2D",
    6: "DEQUANTIZE",
    9: "FULLY_CONNECTED",
    22: "RESHAPE",
    25: "SOFTMAX",
    114: "QUANTIZE",
}

PADDING = {0: "SAME", 1: "VALID"}
ACTIVATION = {0: "NONE", 1: "RELU", 2: "RELU_N1_TO_1", 3: "RELU6"}


def _parse_options(op_name, t):
    """Builtin options table -> dict, per schema.fbs field order."""
    if t is None:
        return {}
    if op_name == "CONV_2D":
        return {
            "padding": PADDING[t.i8f(0)],
            "stride_w": t.i32f(1),
            "stride_h": t.i32f(2),
            "activation": ACTIVATION[t.i8f(3)],
            "dilation_w": t.i32f(4, 1),
            "dilation_h": t.i32f(5, 1),
        }
    if op_name == "DEPTHWISE_CONV_2D":
        return {
            "padding": PADDING[t.i8f(0)],
            "stride_w": t.i32f(1),
            "stride_h": t.i32f(2),
            "depth_multiplier": t.i32f(3),
            "activation": ACTIVATION[t.i8f(4)],
            "dilation_w": t.i32f(5, 1),
            "dilation_h": t.i32f(6, 1),
        }
    if op_name == "AVERAGE_POOL_2D":
        return {
            "padding": PADDING[t.i8f(0)],
            "stride_w": t.i32f(1),
            "stride_h": t.i32f(2),
            "filter_w": t.i32f(3),
            "filter_h": t.i32f(4),
            "activation": ACTIVATION[t.i8f(5)],
        }
    if op_name == "FULLY_CONNECTED":
        return {"activation": ACTIVATION[t.i8f(0)]}
    if op_name == "SOFTMAX":
        return {"beta": t.f32f(0)}
    return {}


class Tensor:
    def __init__(self, t, buffers):
        self.shape = t.vec_i32(0)
        self.dtype = TENSOR_TYPE.get(t.i8f(1), "?%d" % t.i8f(1))
        self.buffer = t.u32f(2)
        self.name = t.string(3)
        self.data = buffers[self.buffer]
        q = t.indirect(4)
        self.scale = []
        self.zero_point = []
        self.quantized_dimension = 0
        if q is not None:
            qt = _Table(t.b, q)
            self.scale = qt.vec_f32(2)
            self.zero_point = qt.vec_i64(3)
            self.quantized_dimension = qt.i32f(5)


class Operator:
    def __init__(self, o, opcode_names):
        self.name = opcode_names[o.u32f(0)]
        self.inputs = o.vec_i32(1)
        self.outputs = o.vec_i32(2)
        p = o.indirect(4)
        self.options = _parse_options(self.name, _Table(o.b, p) if p is not None else None)


class Model:
    def __init__(self, path):
        with open(path, "rb") as f:
            data = f.read()
        buf = _Buf(data)
        assert data[4:8] == b"TFL3", "not a TFLite flatbuffer"
        root = _Table(buf, buf.u32(0))
        self.version = root.u32f(0)

        opcode_names = []
        for oc in root.vec_tables(1):
            code = max(oc.i8f(0), oc.i32f(3))
            opcode_names.append(BUILTIN_OP.get(code, "OP_%d" % code))

        buffers = [b.vec_u8_bytes(0) for b in root.vec_tables(4)]

        sg = root.vec_tables(2)[0]
        self.tensors = [Tensor(t, buffers) for t in sg.vec_tables(0)]
        self.inputs = sg.vec_i32(1)
        self.outputs = sg.vec_i32(2)
        self.operators = [Operator(o, opcode_names) for o in sg.vec_tables(3)]

    def dump(self):
        lines = []
        for i, op in enumerate(self.operators):
            ins = ", ".join(
                "%d:%s%s" % (t, self.tensors[t].dtype, self.tensors[t].shape)
                for t in op.inputs
                if t >= 0
            )
            outs = ", ".join(
                "%d:%s%s" % (t, self.tensors[t].dtype, self.tensors[t].shape)
                for t in op.outputs
            )
            lines.append("op%-2d %-20s in[%s] out[%s] %s" % (i, op.name, ins, outs, op.options))
        return "\n".join(lines)
