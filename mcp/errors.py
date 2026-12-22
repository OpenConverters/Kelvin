"""Why a Kelvin tool call failed, as a fixed code.

Every failure a tool raises carries a `Reason`, set WHERE the error is raised (the exception's
`.reason`), so the usage log, the HTTP API and the tests branch on the code and never on the
message. Messages are for people and may be reworded freely; a new kind of failure gets a new
enum value, never a sentence for callers to grep.

`reason_of()` reads the code back off an exception. It follows the `raise ... from` chain
(FastMCP wraps every tool error in a ToolError whose cause is the original exception) and knows
the exception TYPES of the layers below Kelvin's own code: pydantic's argument validation (by its
error type codes) and the native engine's exception classes. Anything else is UNCLASSIFIED: a
raise site still to be given its code, worth a look in the log.
"""

from __future__ import annotations

import enum
from collections.abc import Iterable


class Reason(str, enum.Enum):
    # The call itself.
    UNKNOWN_TOOL = "UNKNOWN_TOOL"            # no tool by that name
    MISSING_ARGUMENT = "MISSING_ARGUMENT"    # a required argument (or requirement key) is absent
    INVALID_ARGUMENT = "INVALID_ARGUMENT"    # an argument has the wrong JSON type (schema check)
    # The catalogue vocabulary.
    UNKNOWN_FAMILY = "UNKNOWN_FAMILY"        # not one of the engine's families
    UNKNOWN_FIELD = "UNKNOWN_FIELD"          # a filter / sort / histogram field the family lacks
    INVALID_VALUE = "INVALID_VALUE"          # a value of the wrong form (scalar for a range, "100V")
    UNKNOWN_MANUFACTURER = "UNKNOWN_MANUFACTURER"  # no target maker named has parts in the family
    # The answer.
    NOT_FOUND = "NOT_FOUND"                  # no part with that MPN (or no such job / handle)
    AMBIGUOUS = "AMBIGUOUS"                  # the MPN names parts in several families / rows
    NOT_SUPPORTED = "NOT_SUPPORTED"          # e.g. a family with no cross-reference model
    NO_CANDIDATES = "NO_CANDIDATES"          # the selector or ranker rejected every part
    PUBLIC_LIMIT = "PUBLIC_LIMIT"            # beyond what the public server returns
    NOT_READY = "NOT_READY"                  # a job asked for before it finished
    BOM_UNREADABLE = "BOM_UNREADABLE"        # the BOM file could not be read as a BOM
    BOM_TOO_LARGE = "BOM_TOO_LARGE"          # the BOM file is over a size limit (bomfile.LIMITS)
    JOB_FAILED = "JOB_FAILED"                # the result of a job that failed was asked for
    # Below the tool.
    ENGINE_REJECTED = "ENGINE_REJECTED"      # the native engine refused, reason not classified
    DATA_ERROR = "DATA_ERROR"                # the engine could not read the catalogue (DataError)
    INDEX_UNAVAILABLE = "INDEX_UNAVAILABLE"  # the exact-MPN part index is missing or stale
    WORKER_ERROR = "WORKER_ERROR"            # the cross-reference worker died or failed unclassified
    WORKER_TIMEOUT = "WORKER_TIMEOUT"        # the worker did not answer in time and was stopped
    STORAGE_ERROR = "STORAGE_ERROR"          # a result could not be written to or read from disk
    CONFIGURATION = "CONFIGURATION"          # the server is set up wrong (no catalogue dir, ...)
    UNCLASSIFIED = "UNCLASSIFIED"            # a raise site with no code yet


class KelvinError(ValueError):
    """A caller-facing failure with its reason. A ValueError, so code that already catches
    ValueError (the HTTP API, the tests) keeps working. `choices` are the values that would have
    been accepted in place of the refused one, nearest first, where the raiser knows them."""

    def __init__(self, reason: Reason, message: str, choices: Iterable[str] = ()):
        super().__init__(message)
        self.reason = Reason(reason)
        self.choices: tuple[str, ...] = tuple(choices)


class KelvinRuntimeError(RuntimeError):
    """A failure of the machinery (a worker that died), with its reason."""

    def __init__(self, reason: Reason, message: str):
        super().__init__(message)
        self.reason = Reason(reason)


# The HTTP status of each reason, for every route (api.py, the pages, any uncaught error).
HTTP_STATUS: dict[Reason, int] = {
    Reason.UNKNOWN_TOOL: 404,
    Reason.MISSING_ARGUMENT: 400,
    Reason.INVALID_ARGUMENT: 400,
    Reason.UNKNOWN_FAMILY: 400,
    Reason.UNKNOWN_FIELD: 400,
    Reason.INVALID_VALUE: 400,
    Reason.UNKNOWN_MANUFACTURER: 400,
    Reason.NOT_FOUND: 404,
    Reason.AMBIGUOUS: 400,
    Reason.NOT_SUPPORTED: 404,
    Reason.NO_CANDIDATES: 404,
    Reason.PUBLIC_LIMIT: 400,
    Reason.NOT_READY: 503,
    Reason.BOM_UNREADABLE: 400,
    Reason.BOM_TOO_LARGE: 413,
    Reason.JOB_FAILED: 500,
    Reason.ENGINE_REJECTED: 400,
    Reason.DATA_ERROR: 503,
    Reason.INDEX_UNAVAILABLE: 503,
    Reason.WORKER_ERROR: 503,
    Reason.WORKER_TIMEOUT: 504,
    Reason.STORAGE_ERROR: 503,
    Reason.CONFIGURATION: 503,
    Reason.UNCLASSIFIED: 500,
}
# On a page the family is part of the path, so an unknown one is a page that does not exist.
PAGE_HTTP_STATUS = {**HTTP_STATUS, Reason.UNKNOWN_FAMILY: 404}

# Seconds, where the same request can succeed later without anybody changing anything.
RETRY_AFTER: dict[Reason, int] = {Reason.NOT_READY: 5, Reason.WORKER_ERROR: 5,
                                  Reason.WORKER_TIMEOUT: 30}

# What an outside caller is told where the error itself may name files of this server.
_FAULT_TEXT: dict[Reason, str] = {
    Reason.DATA_ERROR: "Kelvin could not read its catalogue; this is a fault on the server.",
    Reason.INDEX_UNAVAILABLE: "the index of part numbers is not available for this catalogue; this "
                              "is a fault on the server.",
    Reason.WORKER_ERROR: "the cross-reference worker failed; retry in a few seconds.",
    Reason.STORAGE_ERROR: "Kelvin could not store or read a result on its disk; this is a fault on "
                          "the server.",
    Reason.CONFIGURATION: "the server is not set up correctly; this is a fault on the server.",
    Reason.UNCLASSIFIED: "internal error; this is a fault on the server.",
}


def public_message(error: BaseException, reason: Reason) -> str:
    """The error's own message, or a fixed one for the faults whose message may hold a path."""
    return _FAULT_TEXT.get(reason) or str(error)


def reason_of(error: BaseException, engine=None) -> Reason:
    """The reason code of a failed call. `engine` is the PyKelvin module (its exception classes
    classify what the engine raised)."""
    try:
        from pydantic import ValidationError
    except ImportError:                                   # pragma: no cover
        ValidationError = ()                              # type: ignore[assignment]
    try:
        from sitemaps import PartIndexError
    except ImportError:                                   # pragma: no cover
        PartIndexError = ()                               # type: ignore[assignment]
    seen: set[int] = set()
    current: BaseException | None = error
    while current is not None and id(current) not in seen:
        seen.add(id(current))
        code = getattr(current, "reason", None)
        if isinstance(code, Reason):
            return code
        if ValidationError and isinstance(current, ValidationError):
            kinds = {e.get("type") for e in current.errors()}
            return Reason.MISSING_ARGUMENT if "missing" in kinds else Reason.INVALID_ARGUMENT
        if PartIndexError and isinstance(current, PartIndexError):
            return Reason.INDEX_UNAVAILABLE
        if engine is not None:
            if isinstance(current, engine.InvalidOptions):
                return _engine_refusal(current, engine)
            if isinstance(current, engine.NoCandidates):
                return Reason.NO_CANDIDATES
            if isinstance(current, engine.DataError):
                return Reason.DATA_ERROR
        current = current.__cause__
    return Reason.UNCLASSIFIED


def _engine_refusal(error: BaseException, engine) -> Reason:
    """The Reason for the engine's InvalidOptions, from the reason enum the engine attaches
    (PyKelvin.InvalidReason, ABT #3693) — never from its message. A refusal the engine has not
    classified, or an engine too old to classify any, stays ENGINE_REJECTED."""
    codes = getattr(engine, "InvalidReason", None)
    code = getattr(error, "reason", None)
    if codes is None or code is None:
        return Reason.ENGINE_REJECTED
    table = {
        codes.MISSING_REQUIREMENT: Reason.MISSING_ARGUMENT,
        codes.UNKNOWN_REQUIREMENT: Reason.UNKNOWN_FIELD,
        codes.UNKNOWN_OPTION: Reason.UNKNOWN_FIELD,
        codes.INVALID_VALUE: Reason.INVALID_VALUE,
        codes.UNCLASSIFIED: Reason.ENGINE_REJECTED,
    }
    return table.get(code, Reason.ENGINE_REJECTED)
