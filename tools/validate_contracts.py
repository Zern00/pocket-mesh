#!/usr/bin/env python3
"""Check both OpenAPI documents, directional review messages and complete handoff examples."""

import csv
import hashlib
import math

from jsonschema import Draft202012Validator, FormatChecker, ValidationError
from openapi_spec_validator import validate

from contract_cases import SCHEMAS, contracts, operations, read_json, resolve, response_content
from contract_samples import VIEWS, samples


FORMATS = FormatChecker()


def check(condition, message):
    if not condition:
        raise ValueError(message)


def rejects(test, *args):
    try:
        test(*args)
    except (ValueError, ValidationError):
        return
    raise ValueError(f"{test.__name__} accepted an invalid case")


def validate_value(document, schema, value):
    Draft202012Validator(document, format_checker=FORMATS).evolve(schema=schema).validate(value)


def validate_content(api, content, example, field, files):
    if not content:
        check(field not in example, f"Unexpected {field}")
        return
    value = example[field]
    media, part = next(iter(content.items()))
    validate_value(api, part["schema"], value)
    if media == "multipart/form-data":
        for key, encoding in part["encoding"].items():
            check(value[key] in files, f"Missing file for {key}")
            check("image/png" in encoding["contentType"], "Fixture needs PNG support")
            if key in VIEWS:
                check(value[key] == f"{key}.png", f"Unexpected view for {key}")
    elif media == "model/gltf-binary":
        check(value in files and files[value][:4] == b"glTF", "Expected GLB fixture")
    elif media == "image/png":
        check(value in files and files[value][:4] == b"\x89PNG", "Expected PNG fixture")
    elif media == "application/problem+json":
        check(value["status"] == example["status"], "Problem status differs from HTTP status")


def validate_http(documents, cases, files):
    routes = operations(documents)
    successes = set()
    playback_keys = set()
    for case in cases:
        name = case["operationId"]
        service, method, path, refs, operation = routes[name]
        api = documents[service]
        try:
            params = [resolve(api, ref) for ref in refs]
            supplied = case.get("parameters", {})
            check(set(supplied) <= {p["name"] for p in params}, "Unknown parameter")
            for param in params:
                key = param["name"]
                if param.get("required") or key in supplied:
                    validate_value(api, param["schema"], supplied[key])
            playback_key = service, method, path.format(**supplied), case["status"]
            check(playback_key not in playback_keys, "Ambiguous playback example")
            playback_keys.add(playback_key)
            request = operation.get("requestBody", {}).get("content", {})
            response = response_content(api, operation, case["status"])
            validate_content(api, request, case, "request", files)
            validate_content(api, response, case, "response", files)
            if case["status"] < 300:
                successes.add(name)
        except (ValidationError, ValueError, KeyError) as error:
            raise ValueError(f"{name} ({method} {path}) {error}") from error
    check(successes == set(routes), f"Missing successful examples for {set(routes) - successes}")
    print(f"Validated {len(cases)} HTTP cases across {len(routes)} operations")


def check_anchor(anchor):
    check(math.isclose(math.fsum(anchor["barycentric"]), 1, abs_tol=1e-5), "Non-unit weights")


def validate_anchors(api):
    with (SCHEMAS / "examples/anchors.tsv").open(encoding="utf-8") as data:
        for row in csv.DictReader(data, delimiter="\t"):
            anchor = {k: int(row[k]) for k in ("nodeIndex", "primitiveIndex", "triangleIndex")}
            anchor["barycentric"] = [float(row[k]) for k in ("a", "b", "c")]
            try:
                validate_value(api, api["components"]["schemas"]["SurfaceAnchor"], anchor)
                check_anchor(anchor)
                accepted = True
            except (ValidationError, ValueError):
                accepted = False
            check(accepted == (row["valid"] == "1"), f"Unexpected anchor validity {row}")


def check_embedding(value, space, dimension):
    vector = value["vector"]
    check(value["spaceId"] == space, "Embedding space mismatch")
    check(value["dimension"] == dimension == len(vector), "Wrong vector dimension")
    check(math.isclose(math.hypot(*vector), 1, abs_tol=1e-5), "Embedding must have unit norm")


def validate_review(schema, trace, session, note):
    def message(direction, data):
        branch = schema["$defs"][direction + "Message"]
        validate_value(schema, branch, data)
        check(data["sessionId"] == session["id"], "Cross-session event")
        check(data["assetVersionId"] == session["assetVersionId"], "Cross-version event")
        payload = data["payload"]
        if payload.get("anchor") is not None:
            check_anchor(payload["anchor"])
            check(payload["anchor"] == note["anchor"], "Fixture pointer left the selected surface")

    snapshot = None
    ids, sequences, revisions = set(), {}, {}
    for step in trace:
        data, direction = step["message"], step["direction"]
        validate_value(schema, schema, data)
        message(direction, data)
        other = "client" if direction == "server" else "server"
        rejects(validate_value, schema, schema["$defs"][other + "Message"], data)
        check(data["messageId"] not in ids, "Duplicate message in trace")
        ids.add(data["messageId"])
        kind, payload = data["type"], data["payload"]
        if kind == "session_snapshot":
            snapshot = payload
            participants = {p["id"] for p in snapshot["participants"]}
            check(snapshot["selfParticipantId"] in participants, "Missing local participant")
        elif kind in ("pointer_move", "selection_changed"):
            check(snapshot is not None, "Hint before session snapshot")
            actor = payload.get("participantId", snapshot["selfParticipantId"])
            check(actor in participants, "Unknown participant")
            key = direction, actor, kind
            check(payload["sequence"] > sequences.get(key, -1), "Stale hint in trace")
            sequences[key] = payload["sequence"]
        elif kind.startswith("annotation_"):
            key = payload["annotationId"]
            check(key == note["id"] and payload["revision"] == revisions.get(key, 0) + 1,
                  "Annotation history is inconsistent")
            revisions[key] = payload["revision"]
    pointer = next(x["message"] for x in trace if x["message"]["type"] == "pointer_move"
                   and x["direction"] == "client" and x["message"]["payload"]["anchor"])
    for change in ({"assetVersionId": session["id"]}, {"protocolVersion": 2},
                   {"payload": {**pointer["payload"], "participantId": note["authorId"]}},
                   {"payload": {**pointer["payload"], "sequence": -1}}):
        rejects(message, "client", {**pointer, **change})
    print(f"Validated {len(trace)} directional WebSocket messages and version binding")


def validate_handoffs(documents, cases, ws, files):
    public, ai = documents["openapi"], documents["ai"]
    types = public["components"]["schemas"]
    for key in ("PreviewPack", "Problem"):
        check(types[key] == ai["components"]["schemas"][key], f"Inconsistent {key}")
    check(types["SurfaceAnchor"] == ws["$defs"]["surfaceAnchor"], "Different wire anchors")
    check(set(types["PreviewPack"]["required"]) == set(VIEWS), "Missing canonical views")
    first = {}
    for case in cases:
        if case["status"] < 300:
            first.setdefault(case["operationId"], case)

    upload = first["createAsset"]
    version = first["getAssetVersion"]["response"]
    for case in cases:
        if case["status"] >= 300:
            continue
        if case["operationId"] in ("getAssetVersion", "getGeneration", "getReviewSession"):
            key = {"getAssetVersion": "versionId", "getGeneration": "jobId",
                   "getReviewSession": "sessionId"}[case["operationId"]]
            check(case["parameters"][key] == case["response"]["id"], f"Wrong {key} in response")
        if case["operationId"] == "createAssetVersion":
            reservation = case["response"]
            check(reservation["asset"]["latestVersion"] == version, "Pending version hid ready GLB")
            check(reservation["version"]["assetId"] == reservation["asset"]["id"],
                  "Version belongs to another asset")
    content = files[first["downloadAssetVersionContent"]["response"]]
    digest = hashlib.sha256(content).hexdigest()
    check(upload["request"]["contentSha256"] == digest == version["contentSha256"], "GLB digest")
    check(upload["request"]["contentLength"] == len(content) == version["byteSize"], "GLB size")
    check(upload["response"]["contentUrl"] == f"/api/v1/asset-versions/{version['id']}/content",
          "Upload URL does not match the reserved version")
    check(upload["response"]["version"]["id"] == version["id"], "Wrong reservation")
    for op in ("uploadAssetVersionContent", "getAssetVersion", "downloadAssetVersionContent",
               "createAnnotation", "uploadPreviews", "createReviewSession"):
        check(first[op]["parameters"]["versionId"] == version["id"], f"Wrong version in {op}")
    check(first["uploadPreviews"]["request"] == first["embedPreviews"]["request"], "Preview drift")
    note = first["createAnnotation"]["response"]
    session = first["createReviewSession"]["response"]
    check(note["assetVersionId"] == version["id"] == session["assetVersionId"], "Review drift")
    check(session["websocketUrl"].endswith(f"/sessions/{session['id']}/ws"), "Wrong WS endpoint")
    check(first["createAnnotation"]["request"]["anchor"] == note["anchor"], "Anchor changed")
    check_anchor(note["anchor"])
    validate_review(ws, read_json("examples/review.json"), session, note)

    index = first["embedPreviews"]["response"]
    space, dimension = index["spaceId"], index["dimension"]
    for op in ("embedText", "embedImage", "embedPreviews"):
        check_embedding(first[op]["response"], space, dimension)
    for op, query in (("searchAssetsByText", "embedText"), ("searchAssetsByImage", "embedImage")):
        result = first[op]["response"]["items"][0]
        vector = first[query]["response"]["vector"]
        cosine = sum(a * b for a, b in zip(vector, index["vector"], strict=True))
        check(math.isclose(result["score"], (1 + cosine) / 2), "Wrong cosine conversion")
        check(result["asset"]["id"] == version["assetId"] and result["version"] == version,
              "Search must open the ranked version")
    check(first["getGeneration"]["response"]["assetVersionId"] in {
        case["parameters"]["versionId"] for case in cases
        if case["operationId"] == "downloadAssetVersionContent" and case["status"] == 200
    }, "Generated model cannot be downloaded")

    rejects(check_embedding, {**index, "dimension": dimension + 1}, space, dimension)
    rejects(check_embedding, {**index, "vector": [0] * dimension}, space, dimension)
    rejects(check_embedding, {**index, "spaceId": "other"}, space, dimension)
    rejects(check_anchor, {**note["anchor"], "barycentric": [0.2, 0.2, 0.2]})
    rejects(validate_value, public, types["SurfaceAnchor"], {**note["anchor"], "nodeIndex": -1})
    rejects(validate_value, public, types["AssetVersion"], {**version, "status": "processing"})
    rejects(validate_value, public, types["PreviewPack"], {"front": "front.png"})
    rejects(validate_value, public, types["GenerationJob"],
            {**first["createGeneration"]["response"], "status": "done"})
    rejects(validate_value, public, types["CreateAnnotationRequest"],
            {**first["createAnnotation"]["request"], "authorId": note["authorId"]})
    print("Validated GLB, preview, review, search and generation handoffs and rejection cases")


def main():
    documents = contracts()
    for name, api in documents.items():
        validate(api)
        print(f"Validated schemas/openapi/{name}.yaml")
    ws = read_json("websocket/message.schema.json")
    Draft202012Validator.check_schema(ws)
    cases, files = read_json("examples/http.json"), samples()
    validate_http(documents, cases, files)
    validate_anchors(documents["openapi"])
    validate_handoffs(documents, cases, ws, files)


if __name__ == "__main__":
    main()
