"""Codec gegen die gemeinsamen Testvektoren unter proto/vectors/ (FORMAT.md)."""

from __future__ import annotations

import dataclasses
import json
from pathlib import Path

import pytest
from conftest import VEC_DIR
from nilm import proto

VECTORS = sorted(VEC_DIR.glob("*.json"))


def load(path: Path) -> tuple[dict, bytes]:
    doc = json.loads(path.read_text(encoding="utf-8"))
    hex_text = "".join(line.strip() for line in path.with_suffix(".hex").read_text().splitlines()
                       if not line.startswith("#"))
    data = bytes.fromhex(hex_text)
    assert len(data) == doc["len"]
    return doc, data


def test_vectors_present() -> None:
    names = {p.stem for p in VECTORS}
    for msg in ("events", "rms", "raw", "status", "ack", "sync_req", "sync_resp", "config"):
        assert any(n.startswith(msg) for n in names), msg
    assert len(VECTORS) >= 40


@pytest.mark.parametrize("path", VECTORS, ids=lambda p: p.stem)
def test_vector(path: Path) -> None:
    doc, data = load(path)
    decode = proto.DECODERS[doc["message"]]
    if "error" in doc:
        with pytest.raises(proto.ProtoError) as exc:
            decode(data)
        assert exc.value.code == doc["error"]
        return
    msg = decode(data)
    assert dataclasses.asdict(msg) == doc["fields"]
    if doc["roundtrip"]:
        built = proto.from_dict(doc["message"], doc["fields"])
        assert proto.ENCODERS[doc["message"]](built) == data


def test_encode_rejects_out_of_range() -> None:
    _, data = load(VEC_DIR / "events_normal.json")
    ev = proto.decode_events(data)
    ev.events[0].ch = 8
    with pytest.raises(proto.ProtoError, match="range"):
        proto.encode_events(ev)
    ev.events[0].ch = 0
    ev.events[0].i_pre_ma = 70_000  # passt nicht in u16
    with pytest.raises(proto.ProtoError, match="range"):
        proto.encode_events(ev)


def test_encode_rejects_count_mismatch_and_int24_overflow() -> None:
    _, data = load(VEC_DIR / "raw_small.json")
    chunk = proto.decode_raw(data)
    chunk.samples[0] = 1 << 23
    with pytest.raises(proto.ProtoError, match="range"):
        proto.encode_raw(chunk)
    chunk.samples = chunk.samples[:-1]
    with pytest.raises(proto.ProtoError, match="range"):
        proto.encode_raw(chunk)


def test_rms_rows_time_axis() -> None:
    _, data = load(VEC_DIR / "rms_max512.json")
    m = proto.decode_rms(data)
    rows = m.rows()
    assert len(rows) == 61
    assert rows[-1][0] == m.t_last_us
    assert rows[0][0] == m.t_last_us - 60 * 1_000_000
    assert sorted(rows[0][1]) == [0, 2, 5, 7]  # Maske 0xA5
    assert rows[-1][1][7] == 65_535


def test_events_last_seq() -> None:
    _, data = load(VEC_DIR / "events_max.json")
    assert proto.decode_events(data).last_seq == 101 + 14


def test_config_partial_leaves_unset_fields_none() -> None:
    cfg = proto.Config(cfg_ver=9, op=proto.CfgOp(max_payload=200))
    back = proto.decode_config(proto.encode_config(cfg))
    assert back == cfg and back.det.w_half is None and back.channels == []
    with pytest.raises(proto.ProtoError, match="range"):
        proto.encode_config(proto.Config(cfg_ver=9, op=proto.CfgOp(max_payload=600)))
