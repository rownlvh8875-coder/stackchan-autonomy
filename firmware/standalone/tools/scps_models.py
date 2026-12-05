"""Speech model IDs supported by the SCPS wire format."""

from typing import Final

SPEECH_MODELS: Final = {"gpt-realtime-2.1-mini": 1}


def require_speech_model(value: object) -> str:
    if not isinstance(value, str) or value not in SPEECH_MODELS:
        raise ValueError("an allowlisted speech model is required")
    return value
