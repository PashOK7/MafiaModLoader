"""Generate the two sides of the Win32 mod bridge from the actual public C ABI.

The ABI is append-only. A new field must be reviewed before using it over IPC.
Scalar values are fixed width, object pointers are tokens, arrays carry explicit
bounds. A callback is always entered in the process containing its code.
"""
from pathlib import Path
import hashlib
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "sdk/include/mml/mml.h"
# Process-local CPU, graphics, raw service tables and providers with their own
# nested callback ABIs. Collection requires the same owner's observer,
# whose material stages expose borrowed, reference-counted D3D9 objects.
# Keep the entire group unavailable across the process boundary.
NATIVE = set("""
mem_read mem_write module_base hook unhook service_publish service_find
render_device gfx_pass gfx_pass_remove gfx_pass_views gfx_shared_texture
gfx_shared_fence gfx_show gfx_upscale gfx_show_limited hook_mid code_patch
scene_draw_observe scene_draw_geometry scene_draw_billboard
scene_draw_collect scene_draw_collect_ex scene_draw_collect_features
""".split())
LOCAL = set("game_build game_dir save_dir mod_id mod_dir log reply_append reply_error post".split())
LOCAL.update(("scene_owned_submit", "scene_owned_join", "game_files"))
LOCAL.update(("channel_open", "channel_read", "channel_wait", "channel_write"))

# Elements per input pointer, when the C declaration alone is ambiguous.
ARRAYS = {
    "controls": "count", "acts": "act_count", "flts": "flt_count",
    "points": "times(point_count, 3)", "values": "times(count, 4)",
    "attr": "times(vertices, 4)", "tris": "times(triangle_count, 9)",
    "parts": "count", "pose": "count", "positions": "count",
    "writes": "count", "lods": "count", "rot": "4", "pos": "3",
}
# Counted output functions return the total or written count.
LISTS = set("""
humans_list human_skeleton world_near world_shapes human_items scene_lights
profile_saves model_nodes model_materials scene_pieces actor_meshes web_nodes
pedestrians_list actor_meshes_ex road_seats frame_children actors_list
dropped_items frame_meshes scene_texture_audit_read
""".split())
# Nested pointers in records. Encode lengths ahead of any associated arrays.
NESTED = {
    "MmlScriptResult": {"flt": "flt_count", "act": "act_count", "frm": "frm_count"},
    "MmlFramePoseWrite": {"position": "1", "rotation": "4"},
    "MmlGeomCapture": {"tris": "count*9", "groups": "group_count"},
    "MmlSkinLod": {"bone": "bones", "count": "vertices", "weight": "vertices*8", "index": "vertices*8"},
    "MmlSkinMesh": {"pos": "skin.vertices*3", "normal": "skin.vertices*3",
                    "uv": "skin.vertices*2", "index": "triangles*3"},
    "MmlMeshPiece": {"pos": "vertices*3", "normal": "vertices*3", "index": "triangles*3",
                     "material": "triangles"},
    "MmlSceneCollection": {"missing": "missing_count"},
    "MmlShaderRule": {"vs_code": "vs_size", "ps_code": "ps_size"},
    "MmlRagdollGrip": {"release_velocity": "1"},
}
NESTED["MmlModelMesh"] = {**NESTED["MmlMeshPiece"], "uv": "vertices*2"}


def parse(header):
    clean = re.sub(r"\s+", " ", re.sub(r"/\*.*?\*/", "", header, flags=re.S))
    structs = dict(re.findall(r"typedef struct (\w+) \{([^{}]*)\} \1;", clean))
    methods = []
    for declaration in structs.pop("MmlHost").split(";")[2:]:
        if not declaration.strip():
            continue
        match = re.fullmatch(r"(.+?)\(\*(\w+)\)\((.*)\)", declaration.strip())
        if not match:
            raise ValueError(declaration)
        methods.append(tuple(part.strip() for part in match.groups()))
    callbacks = {n: (r, a) for r, n, a in
                 re.findall(r"typedef (\w+) \(\*(Mml\w+Fn)\)\(([^;]*)\);", clean)}
    for part in ("query", "impact", "exclude"):
        match = re.search(r"int \(\*" + part + r"\)\(([^;]*)\);", structs["MmlProjectileProvider"])
        if not match:
            raise ValueError(f"unrecognized MmlProjectileProvider.{part}")
        callbacks["MmlProjectile" + part.capitalize() + "Fn"] = ("int", match[1])
    # Gearbox state and commands contain fixed-width values. Car handles are
    # tokens. Only the worker invokes the callback and owns its user pointer.
    if len(methods) != 334:
        raise ValueError("review any new MmlHost members for cross-process safety")
    return structs, methods, callbacks


def record(name, fields, needed):
    first, last = [], []
    for decl in fields.strip().rstrip(";").split(";"):
        typ, names = re.fullmatch(r"((?:const )?(?:struct )?\w+) (.+)", decl.strip()).groups()
        base = typ.removeprefix("const ").removeprefix("struct ")
        if base.startswith("Mml"):
            needed.add(base)
        for part in names.split(", "):
            key = re.fullmatch(r"[* ]*(?:const \*)?(\w+)(?:\[\w+\])*", part).group(1)
            ref = "v." + key
            length = NESTED.get(name, {}).get(key)
            if name == "MmlPropPhysicsRequest" and key == "walk":
                last.append("if (v.size >= sizeof(v)) c.nested(v.walk, 1);")
                continue
            if name == "MmlEvent" and key in ("device", "scene"):
                # The event itself (e.g. RENDER_BEGIN) is useful for drawing
                # via SDK functions, even in a process with no D3D device.
                continue
            if name == "MmlEvent" and base.startswith("Mml") and "*" in part:
                length = "1"
            if length:
                count, _, factor = length.partition("*")
                if not count.isdigit():
                    count = "v." + count
                if factor:
                    count = f"times({count}, {factor})"
                last.append(f"c.nested({ref}, {count});")
            elif name == "MmlProjectileHit" and key == "object":
                # Provider-defined bits, never a game pointer or table index.
                first.append("c.length(v.object);")
            elif typ == "uintptr_t":
                first.append(f"c.identity({ref});")
            elif typ == "size_t":
                first.append(f"c.length({ref});")
            elif key == "size" and typ == "uint32_t":
                first.append("c.version(v);")
            else:
                if "*" in part and typ not in ("void", "const void", "const char"):
                    raise ValueError(f"{name}.{key} needs a bound")
                first.append(f"c.field({ref});")
    return f"template<class C> void fields(C &c, {name} &v) {{\n    " + "\n    ".join(first + last) + "\n}"


def args_of(args):
    result = []
    for arg in [] if args == "void" else args.split(", "):
        match = re.fullmatch(r"((?:const )?\w+(?: \*(?:const \*|\*)?)?) *(\w+?)(?:\[(\d+)\])?", arg)
        if not match:
            raise ValueError(arg)
        typ, name, count = match.groups()
        if count:
            typ += " *"
        result.append((typ, name, count))
    return result


# Caller-owned versions that explicitly support a smaller historical prefix.
PREFIX = {
    "MmlOrderState": "sizeof(uint32_t)", "MmlFrameStats": "sizeof(uint32_t)",
    "MmlStats": "offsetof(MmlStats, money_spent)", "MmlSoundState": "sizeof(uint32_t)",
    "MmlHumanAnim": "sizeof(uint32_t)", "MmlItemDef": "offsetof(MmlItemDef, collected)",
    "MmlTransportOccupant": "offsetof(MmlTransportOccupant, shot_id)",
    "MmlTextureAuditSettings": "offsetof(MmlTextureAuditSettings, flags)",
}


def generate_call(name, ret, raw, opcode, callbacks_used, needed, sized, reverse=False):
    """Emit the caller and the receiving case together to keep ordering exact."""
    args = args_of(raw)
    send, receive, encode, decode = [], [], [], []
    if reverse:
        member = {"MmlPedCarImpactFn": "second", "MmlProjectileImpactFn": "second",
                  "MmlProjectileExcludeFn": "third"}.get(name, "fn")
        send += ["auto &slot = *static_cast<Slot *>(user);", "auto &peer = *slot.peer;",
                 "Writer tx(peer);", f"tx.field(slot.{member});", "tx.field(slot.user);"]
        receive += [f"auto fn = reinterpret_cast<{name}>(rx.get<uint32_t>());",
                    "auto user = reinterpret_cast<void *>(rx.get<uint32_t>());"]
    else:
        send += ["auto &peer = current();", "Writer tx(peer);"]
        receive += [f"require(peer.api->{name} != nullptr);"]
    names = {a for _, a, _ in args}
    if name == "model_mesh":
        send += ["if (out && peer.cachedMesh(model, node, lod, out)) return 1;"]
    if name == "MmlCommandFn":
        encode += ["tx.field(reply_local.failed);", "tx.string(reply_local.text.c_str());"]
        decode += ["bool error = rx.get<bool>();", "const char *text = rx.get<const char *>();",
                   "if (error) peer.api->reply_error(reply, text);",
                   "else peer.api->reply_append(reply, text, size_t(-1));"]
    expr = {}
    # Scalars precede arrays, including their lengths and capacities.
    for typ, arg, bound in sorted(args, key=lambda a: "*" in a[0]):
        expr[arg] = arg
        if typ == "MmlMod *" and reverse:
            send += [f"tx.field({arg} == peer.mod);", f"tx.field(static_cast<const void *>({arg}));"]
            receive += ["bool ownClient = rx.get<bool>();",
                        f"auto {arg} = static_cast<MmlMod *>(rx.get<void *>());",
                        f"if (ownClient) {arg} = rx.peer.mod;"]
        elif typ == "MmlMod *":
            expr[arg] = "peer.mod"
            send.append("require(mod == peer.mod);")
        elif arg == "user":
            if not reverse:
                expr[arg] = "callback"
        elif typ == "MmlReply *":
            receive.append("MmlReply reply_local;")
            expr[arg] = "&reply_local"
        elif typ == "const MmlProjectileProvider *":
            callbacks_used.update(("MmlProjectileQueryFn", "MmlProjectileImpactFn", "MmlProjectileExcludeFn"))
            send += ["if (provider && (provider->size < sizeof(*provider) || !provider->query || !provider->impact)) return 0;",
                     "tx.field(provider != nullptr);", "if (provider) {",
                     "    tx.field(reinterpret_cast<uint32_t>(provider->query));",
                     "    tx.field(reinterpret_cast<uint32_t>(provider->impact));",
                     "    tx.field(reinterpret_cast<uint32_t>(provider->exclude));",
                     "    tx.field(reinterpret_cast<uint32_t>(user));", "}"]
            receive += ["MmlProjectileProvider provider{};", "auto callback = rx.get<bool>() ? peer.provider(rx) : nullptr;",
                        "if (callback) {", "    require(callback->fn && callback->second);",
                        "    provider = {sizeof provider, &send_MmlProjectileQueryFn, &send_MmlProjectileImpactFn,",
                        "        callback->third ? &send_MmlProjectileExcludeFn : nullptr};", "}"]
            expr[arg] = "callback ? &provider : nullptr"
        elif name == "projectile_human_hit" and arg == "segment":
            send.append("if (!segment || segment != peer.impactSegment) return -1;")
            receive.append("auto segment = peer.impactSegment;")
        elif typ == "const MmlPedMotionProvider *":
            callbacks_used.update(("MmlPedMotionFn", "MmlPedCarImpactFn"))
            send += ["require(!provider || provider->size >= sizeof(*provider));",
                     "tx.field(provider != nullptr);", "if (provider) {",
                     "    tx.field(reinterpret_cast<uint32_t>(provider->filter));",
                     "    tx.field(reinterpret_cast<uint32_t>(provider->impact));",
                     "    tx.field(uint32_t(0));", "    tx.field(reinterpret_cast<uint32_t>(provider->user));", "}"]
            receive += ["MmlPedMotionProvider provider{};", "auto slot = rx.get<bool>() ? peer.provider(rx) : nullptr;",
                        "if (slot) provider = {sizeof provider, slot->fn ? &send_MmlPedMotionFn : nullptr,",
                        "    slot->second ? &send_MmlPedCarImpactFn : nullptr, slot};"]
            expr[arg] = "slot ? &provider : nullptr"
        elif typ.endswith("Fn"):
            callbacks_used.add(typ)
            send += [f"tx.field(reinterpret_cast<uint32_t>({arg}));",
                     "tx.field(reinterpret_cast<uint32_t>(user));"]
            receive += ["auto callback = peer.callback(rx);"]
            expr[arg] = f"callback ? &send_{typ} : nullptr"
        elif typ == "size_t":
            send.append(f"tx.length({arg});")
            receive.append(f"size_t {arg} = rx.get<uint32_t>();")
        elif "*" not in typ or typ == "const char *" or (
                typ in ("void *", "const void *") and arg not in ("buf", "data", "dst")):
            send.append(f"tx.field({arg});")
            receive.append(f"auto {arg} = rx.get<{typ}>();")
        else:
            base = typ.removeprefix("const ").removesuffix("*").strip().removesuffix("const").strip()
            if base.startswith("Mml"):
                needed.add(base)
            if base == "void":
                base = "uint8_t"
            output = not typ.startswith("const ") and typ != "void *const *"
            count = bound or "1"
            written = None
            if name == "MmlProjectileExcludeFn" and arg == "objects":
                count = "capacity"
                written = "writtenCount(capacity, result)"
            elif name in LISTS and arg in ("out", "slots"):
                count = next(k for k in ("max", "capacity") if k in names)
                written = f"writtenCount({count}, result)"
            elif base == "uint8_t":
                count = "count" if name == "loading_read" else ("cap" if output else "n")
                if output:
                    written = "result ? count : 0" if name == "loading_read" else f"writtenCount({count}, result)"
            elif base == "char":
                count = "cap" if "cap" in names else "size"
            elif not output and not bound:
                if arg in ARRAYS and (arg != "pose" or name == "human_get_up_pose") and (
                        base == "float" or arg not in ("rot", "pos")):
                    count = ARRAYS[arg]
                elif base in ("float", "void *"):
                    raise ValueError(f"unbounded array {name}.{arg}")
            # These optional outputs stay untouched if the native lookup
            # returned null. A zeroed scratch slot is not a result.
            if output and name in ("road_seat_of", "railway_passenger", "railway_carriage_frame"):
                written = "result ? 1 : 0"
            inout = output and ((reverse and name != "MmlProjectileExcludeFn") or
                                name in ("ragdoll_grip", "projectile_human_hit"))
            read_arg = not output or inout
            cast = "static_cast<" + ("const " if not output else "") + "uint8_t *>" if base == "uint8_t" else ""
            ptr = f"{cast}({arg})" if cast else arg
            # Counted arrays use the fixed element stride from the contract.
            # MmlHit is entirely host-initialized. Other single versioned
            # records require the Win32 caller's size before widening.
            initialized = base in ("MmlHit", "MmlExhaust") or name == "particle_def"
            versioned = (not reverse and base in sized and not initialized and count == "1")
            if versioned:
                minimum = PREFIX.get(base, f"sizeof({base})")
                send.append(f"require(!{ptr} || {ptr}->size >= {minimum});")
                if base in ("MmlItemDef", "MmlTransportOccupant", "MmlTextureAuditSettings") and not output:
                    send += [f"{base} copy{{}};", f"if ({ptr}) {{",
                             f"    memcpy(&copy, {ptr}, {ptr}->size >= sizeof(copy) ? sizeof(copy) : {minimum});",
                             "    copy.size = sizeof(copy);", "}"]
                    ptr = f"{ptr} ? &copy : nullptr"
            send.append(f"tx.array({ptr}, {count}, {str(read_arg).lower()});")
            receive.append(f"auto {arg} = rx.array<{base}>({count}, {str(read_arg).lower()});")
            if name == "MmlPropPhysicsFn":
                # Only the borrowed contact is writable. Keep the original
                # storage and the request in the process owning the callback.
                receive += ["auto walk = request ? request->walk : nullptr;"]
                encode += ["tx.output(walk, 1);"]
                decode += ["if (request && request->size >= sizeof(*request)) rx.output(request->walk, 1);"]
            if output:
                encode.append(f"tx.output({arg}, {written or count});")
                if name in ("ragdoll_grip", "MmlRagdollGripFn"):
                    decode.append("auto original = request ? request->release_velocity : nullptr;")
                if versioned and base in PREFIX:
                    decode.append(f"rx.prefix({ptr});")
                else:
                    decode.append(f"rx.output({ptr}, {written or count});")
                if name in ("ragdoll_grip", "MmlRagdollGripFn"):
                    decode.append("if (request) request->release_velocity = original;")
    if name == "MmlProjectileImpactFn":
        send.append("ImpactScope currentImpact(peer, segment);")
        receive.append("ImpactScope currentImpact(rx.peer, segment);")
    receive.append("rx.finish();")
    invocation = ("fn" if reverse else "peer.api->" + name) + "(" + ", ".join(expr[a] for _, a, _ in args) + ");"
    if ret != "void":
        receive.append("auto result = " + invocation)
        receive.append("tx.length(result);" if ret == "size_t" else "tx.field(result);")
    else:
        receive.append(invocation)
    receive += encode + ["break;"]
    send.append(f"auto rx = peer.call({opcode}, tx);")
    if name == "model_mesh":
        send.append("if (out) rx.storage = &peer.models[model].storage;")
    if name == "model_close":
        send.append("peer.models.erase(model);")
    if name in ("scene_pieces", "actor_meshes", "actor_meshes_ex", "frame_meshes"):
        send.append("rx.storage = &peer.frameData;")
    if name == "skin_get":
        send.append("peer.skin.clear(); rx.storage = &peer.skin;")
    if ret != "void":
        send.append(f"auto result = rx.get<{'uint32_t' if ret == 'size_t' else ret}>();")
    send += decode + ["rx.finish();"]
    if name == "model_mesh":
        send.append("if (result && out) peer.models[model].meshes[{node, lod}] = *out;")
    if ret != "void":
        send.append("return result;")
    default = "return {};" if ret != "void" else "return;"
    if name in ("MmlCommandFn", "projectile_human_hit"):
        default = "return -1;"
    if reverse:
        fail = f"static_cast<Slot *>(user)->peer->failed(e.what()); {default}"
    else:
        fail = f"workerError(e.what()); {default}"
    caller = (f"static {ret} send_{name}({raw}) {{\n    try {{\n        " +
              "\n        ".join(send) + "\n    } catch (const std::exception &e) { " + fail + " }\n}")
    receiver = (f"case {opcode}: {{ // {name}\n    " + "\n    ".join(receive) + "\n}")
    return caller, receiver


def generate():
    text = HEADER.read_text(encoding="utf-8")
    structs, methods, callbacks = parse(text)
    sized = {n for n, body in structs.items() if body.strip().startswith(("uint32_t size;", "uint32_t size,"))}
    needed, used, attrs = set(), set(), []
    clients, hosts, reverse_clients, reverse_hosts = [], [], [], []
    for i, (ret, method, raw) in enumerate(methods, 1):
        if method in NATIVE:
            continue
        attrs.append(f"COMPAT_FUNCTION({method}, {i})")
        if method in LOCAL:
            continue
        client, host = generate_call(method, ret, raw, i, used, needed, sized)
        clients.append(client)
        hosts.append(host)
    for i, callback in enumerate(sorted(used), 1000):
        ret, raw = callbacks[callback]
        host, client = generate_call(callback, ret, raw, i, used, needed, sized, reverse=True)
        reverse_hosts.append(host)
        reverse_clients.append(client)
    records = {}
    while todo := sorted(needed - records.keys() - {"MmlEventType", "MmlRagdollGripOp", "MmlPropPhysicsOp"}):
        for name in todo:
            records[name] = record(name, structs[name], needed)
    out = ["// Generated by tools/gen_compat32.py. Include with exactly one selector."]
    wire = (ROOT / "compat32/wire.h").read_text(encoding="utf-8")
    contract = hashlib.sha256((text + wire + Path(__file__).read_text(encoding="utf-8")).encode()).hexdigest()[:16]
    for key, lines in (("WIRE_SCHEMA", [f"constexpr uint64_t schema = 0x{contract}ULL;", *records.values()]),
                       ("COMPAT_FUNCTION", attrs),
                       ("WORKER_CALLS", clients), ("HOST_CALLS", hosts),
                       ("WORKER_CALLBACKS", reverse_clients), ("HOST_CALLBACKS", reverse_hosts)):
        out += [f"#ifdef {key}", *lines, "#endif"]
    return "\n".join(out) + "\n"


if __name__ == "__main__":
    generated = generate()
    if len(sys.argv) > 1:
        target = Path(sys.argv[1])
        previous = target.read_text(encoding="utf-8") if target.is_file() else None
        if previous != generated:
            if previous is not None and not previous.startswith("// Generated by tools/gen_compat32.py."):
                raise RuntimeError(f"unrecognized generated file {target}")
            target.write_text(generated, encoding="utf-8")
    else:
        print(generated, end="")
