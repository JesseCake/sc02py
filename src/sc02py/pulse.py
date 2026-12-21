"""Sound through the desktop's own sound server: PulseAudio, or PipeWire through its PulseAudio interface.

Streams go to and from the speakers and microphone chosen in the system's sound settings, and show up there (and in
pavucontrol) as "sc02py", so they can be moved to another device while running.  Uses libpulse-simple through ctypes,
so nothing has to be installed.  Where there is no sound server, open_stream raises Unavailable and the caller falls
back to PortAudio (sounddevice) or a player program.
"""
import ctypes as C
import sys

from . import SC02Error

_PLAYBACK, _RECORD = 1, 2                                   # pa_stream_direction_t
_LE = sys.byteorder == "little"
_FORMATS = {"s16": (3 if _LE else 4, 2), "f32": (5 if _LE else 6, 4)}      # pa_sample_format_t, bytes per sample
_DEFAULT = 0xFFFFFFFF                                       # (uint32_t) -1: let the server choose
# pa_error_code_t values that mean "no usable server", as against a server that has no such device:
# access, connection refused, protocol, timeout, no auth key, internal, connection terminated, invalid server
_NO_SERVER = {1, 6, 7, 8, 9, 10, 11, 14}


class Unavailable(Exception):
    """there is no sound server to talk to"""


class _SampleSpec(C.Structure):
    _fields_ = [("format", C.c_int), ("rate", C.c_uint32), ("channels", C.c_uint8)]


class _BufferAttr(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("maxlength", "tlength", "prebuf", "minreq", "fragsize")]


_libs = None


def _load():
    """-> (libpulse-simple, libpulse)"""
    global _libs
    if _libs is None:
        if sys.platform in ("win32", "darwin"):
            raise Unavailable("no PulseAudio on this system")
        try:
            simple, pulse = C.CDLL("libpulse-simple.so.0"), C.CDLL("libpulse.so.0")
        except OSError as e:
            raise Unavailable(str(e)) from None
        err = C.POINTER(C.c_int)
        simple.pa_simple_new.restype = C.c_void_p
        simple.pa_simple_new.argtypes = [C.c_char_p, C.c_char_p, C.c_int, C.c_char_p, C.c_char_p, C.POINTER(_SampleSpec),
                                         C.c_void_p, C.POINTER(_BufferAttr), err]
        simple.pa_simple_free.restype = None
        simple.pa_simple_free.argtypes = [C.c_void_p]
        simple.pa_simple_write.argtypes = [C.c_void_p, C.c_char_p, C.c_size_t, err]
        simple.pa_simple_read.argtypes = [C.c_void_p, C.c_void_p, C.c_size_t, err]
        simple.pa_simple_drain.argtypes = [C.c_void_p, err]
        pulse.pa_strerror.restype = C.c_char_p
        pulse.pa_strerror.argtypes = [C.c_int]
        _libs = simple, pulse
    return _libs


class Stream:
    """One mono stream; use open_stream.  Every call blocks until the sound server has taken or given the data."""

    def __init__(self, record, rate, fmt, latency, name):
        self._s = None
        self._lib, self._pulse = _load()
        code, width = _FORMATS[fmt]
        n = max(1, int(rate * latency)) * width
        # playback: tlength is the whole delay to aim for.  Recording: hand data over in pieces of fragsize, and drop
        # it rather than fall more than maxlength behind.
        if record:
            attr = _BufferAttr(max(8 * n, rate // 5 * width), _DEFAULT, _DEFAULT, _DEFAULT, n)
        else:
            attr = _BufferAttr(_DEFAULT, n, _DEFAULT, _DEFAULT, _DEFAULT)
        err = C.c_int(0)
        self._s = self._lib.pa_simple_new(None, b"sc02py", _RECORD if record else _PLAYBACK, None, name.encode(),
                                          C.byref(_SampleSpec(code, rate, 1)), None, C.byref(attr), C.byref(err))
        if not self._s:
            if err.value in _NO_SERVER:
                raise Unavailable(self._message(err))
            raise SC02Error("could not open the %s through PulseAudio: %s"
                            % ("microphone" if record else "speakers", self._message(err)))

    def _message(self, err):
        return self._pulse.pa_strerror(err.value).decode(errors="replace")

    def _check(self, result, err):
        if result < 0:
            raise SC02Error("the sound server stopped the stream: %s" % self._message(err))

    def write(self, data):
        err = C.c_int(0)
        self._check(self._lib.pa_simple_write(self._s, data, len(data), C.byref(err)), err)

    def read(self, nbytes):
        buf, err = C.create_string_buffer(nbytes), C.c_int(0)
        self._check(self._lib.pa_simple_read(self._s, buf, nbytes, C.byref(err)), err)
        return buf.raw

    def drain(self):
        """wait until everything written has been heard"""
        err = C.c_int(0)
        self._check(self._lib.pa_simple_drain(self._s, C.byref(err)), err)

    def close(self):
        """stop at once"""
        if self._s:
            self._lib.pa_simple_free(self._s)
            self._s = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def open_stream(rate, record=False, fmt="f32", latency=0.02, name="speech"):
    """A mono stream on the system's chosen speakers (or microphone, with record=True).  latency, in seconds, is what
    to ask the server for.  Raises Unavailable if there is no sound server."""
    return Stream(record, rate, fmt, latency, name)


def play(pcm, rate):
    """Play 16-bit mono samples and wait until done."""
    raw = bytes(pcm)
    step = max(1, rate // 10) * 2
    with open_stream(rate, fmt="s16", latency=0.2) as s:
        for i in range(0, len(raw), step):                  # in pieces, so Ctrl-C works
            s.write(raw[i:i + step])
        s.drain()


def record(seconds, rate):
    """Record from the microphone -> float32 samples, as bytes."""
    left, step, out = int(seconds * rate), max(1, rate // 20), []
    with open_stream(rate, record=True, latency=0.05, name="microphone") as s:
        while left > 0:
            out.append(s.read(min(step, left) * 4))
            left -= step
    return b"".join(out)
