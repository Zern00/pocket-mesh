"""Read the same contracts and examples in CI and the loopback mock."""

import json
from pathlib import Path

import yaml


SCHEMAS = Path(__file__).resolve().parents[1] / "schemas"


def read_json(path):
    return json.loads((SCHEMAS / path).read_text(encoding="utf-8"))


def contracts():
    return {
        name: yaml.safe_load((SCHEMAS / "openapi" / f"{name}.yaml").read_text(encoding="utf-8"))
        for name in ("openapi", "ai")
    }


def operations(documents):
    result = {}
    for service, api in documents.items():
        for path, group in api["paths"].items():
            for method, operation in group.items():
                if method == "parameters":
                    continue
                name = operation["operationId"]
                if name in result:
                    raise ValueError(f"Duplicate operationId {name}")
                params = group.get("parameters", []) + operation.get("parameters", [])
                result[name] = (service, method.upper(), path, params, operation)
    return result


def resolve(api, schema):
    if "$ref" not in schema:
        return schema
    ref = schema["$ref"]
    if not ref.startswith("#/"):
        raise ValueError(f"Only local references are allowed in contracts: {ref}")
    target = api
    for part in ref[2:].split("/"):
        target = target[part]
    return target


def response_content(api, operation, status):
    return resolve(api, operation["responses"][str(status)]).get("content", {})
