#include "../core/Trace.h"
#include "cynebyr/runtime/AssetCodec.h"
#include "../core/Prelude.h"

#include "cynebyr/compiler/GraphValidator.h"
#include "cynebyr/core/Hash.h"
#include "cynebyr/core/Version.h"

#include <cstring>
#include <fstream>
#include <type_traits>

namespace cynebyr {
namespace {

enum class Tag : u8 {
    F32 = 1,
    U32 = 2,
    Vec3 = 3,
    Vec4 = 4,
    String = 5,
    Curve = 6,
    Gradient = 7,
    Vec3Array = 8,
    VectorField = 9,
    Block = 10,
};

constexpr u8 kMagic[4] = {'C', 'Y', 'N', 'B'};

// ---------------------------------------------------------------------------------------------
class Writer {
public:
    explicit Writer(std::vector<u8>& out) : out_(out) {}

    void raw(const void* p, std::size_t n) {
        const auto* b = static_cast<const u8*>(p);
        out_.insert(out_.end(), b, b + n);
    }
    template <class T>
    void pod(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        raw(&v, sizeof(T));
    }

    // Record header; returns the offset of the size field to patch.
    std::size_t begin(std::string_view name, Tag tag) {
        pod(cysokl::fnv1a64(name));
        pod(static_cast<u8>(tag));
        const std::size_t sizeAt = out_.size();
        pod(u32{0});
        return sizeAt;
    }
    void end(std::size_t sizeAt) {
        const u32 size = static_cast<u32>(out_.size() - sizeAt - sizeof(u32));
        std::memcpy(out_.data() + sizeAt, &size, sizeof(u32));
    }

    void field(std::string_view name, f32 v) { record(name, Tag::F32, [&] { pod(v); }); }
    void field(std::string_view name, u32 v) { record(name, Tag::U32, [&] { pod(v); }); }
    void field(std::string_view name, const Vec3& v) { record(name, Tag::Vec3, [&] { pod(v); }); }
    void field(std::string_view name, const Vec4& v) { record(name, Tag::Vec4, [&] { pod(v); }); }
    void field(std::string_view name, const std::string& v) {
        record(name, Tag::String, [&] { raw(v.data(), v.size()); });
    }
    void field(std::string_view name, const FloatCurve& c) {
        record(name, Tag::Curve, [&] {
            pod(c.keyCount);
            pod(c.times);
            pod(c.values);
        });
    }
    void field(std::string_view name, const ColorGradient& g) {
        record(name, Tag::Gradient, [&] {
            pod(g.keyCount);
            pod(g.times);
            pod(g.colors);
        });
    }
    void field(std::string_view name, const SharedArray<Vec3>& a) {
        record(name, Tag::Vec3Array, [&] {
            pod(static_cast<u32>(a.size()));
            if (!a.empty()) {
                raw(a.data(), a.size() * sizeof(Vec3));
            }
        });
    }
    void field(std::string_view name, const VectorField3D& f) {
        record(name, Tag::VectorField, [&] {
            pod(f.nx);
            pod(f.ny);
            pod(f.nz);
            pod(f.boundsMin);
            pod(f.boundsMax);
            pod(static_cast<u32>(f.data.size()));
            if (!f.data.empty()) {
                raw(f.data.data(), f.data.size() * sizeof(Vec3));
            }
        });
    }
    template <class F>
    void block(std::string_view name, F&& body) {
        record(name, Tag::Block, body);
    }

private:
    template <class F>
    void record(std::string_view name, Tag tag, F&& body) {
        const std::size_t at = begin(name, tag);
        body();
        end(at);
    }
    std::vector<u8>& out_;
};

// ---------------------------------------------------------------------------------------------
struct Record {
    u64 nameHash = 0;
    Tag tag = Tag::Block;
    std::span<const u8> data;
};

class Reader {
public:
    explicit Reader(std::span<const u8> bytes) : bytes_(bytes) {}

    [[nodiscard]] bool next(Record& r) {
        if (pos_ == bytes_.size()) {
            return false;
        }
        if (bytes_.size() - pos_ < sizeof(u64) + 1 + sizeof(u32)) {
            error_ = true;
            return false;
        }
        std::memcpy(&r.nameHash, bytes_.data() + pos_, sizeof(u64));
        pos_ += sizeof(u64);
        r.tag = static_cast<Tag>(bytes_[pos_]);
        pos_ += 1;
        u32 size = 0;
        std::memcpy(&size, bytes_.data() + pos_, sizeof(u32));
        pos_ += sizeof(u32);
        if (bytes_.size() - pos_ < size) {
            error_ = true;
            return false;
        }
        r.data = bytes_.subspan(pos_, size);
        pos_ += size;
        return true;
    }
    [[nodiscard]] bool failed() const noexcept { return error_; }

private:
    std::span<const u8> bytes_;
    std::size_t pos_ = 0;
    bool error_ = false;
};

class Cursor {
public:
    explicit Cursor(std::span<const u8> d) : d_(d) {}
    template <class T>
    bool pod(T& v) {
        if (d_.size() - pos_ < sizeof(T)) {
            return false;
        }
        std::memcpy(&v, d_.data() + pos_, sizeof(T));
        pos_ += sizeof(T);
        return true;
    }
    bool bytes(void* dst, std::size_t n) {
        if (d_.size() - pos_ < n) {
            return false;
        }
        if (n != 0) {
            std::memcpy(dst, d_.data() + pos_, n);
        }
        pos_ += n;
        return true;
    }

private:
    std::span<const u8> d_;
    std::size_t pos_ = 0;
};

// Decodes a typed field from a record; returns false on type mismatch / corruption.
bool readValue(const Record& r, f32& v) { return r.tag == Tag::F32 && Cursor(r.data).pod(v); }
bool readValue(const Record& r, u32& v) { return r.tag == Tag::U32 && Cursor(r.data).pod(v); }
bool readValue(const Record& r, Vec3& v) { return r.tag == Tag::Vec3 && Cursor(r.data).pod(v); }
bool readValue(const Record& r, Vec4& v) { return r.tag == Tag::Vec4 && Cursor(r.data).pod(v); }
bool readValue(const Record& r, std::string& v) {
    if (r.tag != Tag::String) {
        return false;
    }
    v.assign(reinterpret_cast<const char*>(r.data.data()), r.data.size());
    return true;
}
bool readValue(const Record& r, FloatCurve& c) {
    Cursor cur(r.data);
    return r.tag == Tag::Curve && cur.pod(c.keyCount) && cur.pod(c.times) && cur.pod(c.values) &&
           c.keyCount <= kMaxCurveKeys;
}
bool readValue(const Record& r, ColorGradient& g) {
    Cursor cur(r.data);
    return r.tag == Tag::Gradient && cur.pod(g.keyCount) && cur.pod(g.times) && cur.pod(g.colors) &&
           g.keyCount <= kMaxCurveKeys;
}
bool readValue(const Record& r, SharedArray<Vec3>& a) {
    Cursor cur(r.data);
    u32 n = 0;
    if (r.tag != Tag::Vec3Array || !cur.pod(n) || static_cast<std::size_t>(n) * sizeof(Vec3) > r.data.size()) {
        return false;
    }
    a.resize(n);
    return cur.bytes(a.data(), n * sizeof(Vec3));
}
bool readValue(const Record& r, VectorField3D& f) {
    Cursor cur(r.data);
    u32 n = 0;
    if (r.tag != Tag::VectorField || !cur.pod(f.nx) || !cur.pod(f.ny) || !cur.pod(f.nz) || !cur.pod(f.boundsMin) ||
        !cur.pod(f.boundsMax) || !cur.pod(n) || static_cast<std::size_t>(n) * sizeof(Vec3) > r.data.size()) {
        return false;
    }
    f.data.resize(n);
    return cur.bytes(f.data.data(), n * sizeof(Vec3));
}

// Assigns a record to the reflected field with the same name hash.
template <class Obj>
bool readReflected(Obj& obj, const Record& r, bool& matched) {
    bool ok = true;
    Obj::visitFields(obj, [&](std::string_view name, auto& f) {
        if (!matched && cysokl::fnv1a64(name) == r.nameHash) {
            matched = true;
            ok = readValue(r, f);
        }
    });
    return ok;
}

template <class Obj>
void writeReflected(Writer& w, const Obj& obj) {
    Obj::visitFields(obj, [&](std::string_view name, const auto& f) { w.field(name, f); });
}

constexpr u64 H(std::string_view s) { return cysokl::fnv1a64(s); }

void writeLod(Writer& w, const EmitterLodSettings& lod) {
    w.block("lod", [&] {
        w.field("distances", Vec3{lod.distances[0], lod.distances[1], lod.distances[2]});
        w.field("spawnRateScale",
                Vec4{lod.spawnRateScale[0], lod.spawnRateScale[1], lod.spawnRateScale[2], lod.spawnRateScale[3]});
        w.field("maxDistance", lod.maxDistance);
        w.field("disableCollisionDistance", lod.disableCollisionDistance);
        w.field("disableFluid3DDistance", lod.disableFluid3DDistance);
        w.field("cullBehavior", static_cast<u32>(lod.cullBehavior));
        w.field("lowRateInterval", lod.lowRateInterval);
        w.field("frustumCulling", lod.frustumCulling);
    });
}

bool readLod(std::span<const u8> data, EmitterLodSettings& lod) {
    Reader rd(data);
    Record r;
    while (rd.next(r)) {
        bool ok = true;
        Vec3 v3;
        Vec4 v4;
        u32 u = 0;
        switch (r.nameHash) {
        case H("distances"):
            ok = readValue(r, v3);
            lod.distances = {v3.x, v3.y, v3.z};
            break;
        case H("spawnRateScale"):
            ok = readValue(r, v4);
            lod.spawnRateScale = {v4.x, v4.y, v4.z, v4.w};
            break;
        case H("maxDistance"): ok = readValue(r, lod.maxDistance); break;
        case H("disableCollisionDistance"): ok = readValue(r, lod.disableCollisionDistance); break;
        case H("disableFluid3DDistance"): ok = readValue(r, lod.disableFluid3DDistance); break;
        case H("cullBehavior"):
            ok = readValue(r, u) && u <= static_cast<u32>(CullBehavior::Kill);
            lod.cullBehavior = static_cast<CullBehavior>(u);
            break;
        case H("lowRateInterval"): ok = readValue(r, lod.lowRateInterval); break;
        case H("frustumCulling"): ok = readValue(r, lod.frustumCulling); break;
        default: break; // unknown: skipped (forward compatibility)
        }
        if (!ok) {
            return false;
        }
    }
    return !rd.failed();
}

Status readModule(std::span<const u8> data, VfxModule& out) {
    Reader rd(data);
    Record r;
    bool haveType = false;
    while (rd.next(r)) {
        if (r.nameHash == H("type")) {
            std::string typeName;
            ModuleType t{};
            if (!readValue(r, typeName) || !moduleTypeFromName(typeName, t)) {
                return Status::error(StatusCode::ParseError, "unknown module type in .cynebyr");
            }
            out = makeModule(t);
            haveType = true;
            continue;
        }
        if (!haveType) {
            return Status::error(StatusCode::ParseError, "module record without leading type");
        }
        bool matched = false;
        bool ok = true;
        std::visit([&](auto& m) { ok = readReflected(m, r, matched); }, out);
        if (!ok) {
            return Status::error(StatusCode::ParseError, "module field type mismatch");
        }
    }
    if (rd.failed() || !haveType) {
        return Status::error(StatusCode::ParseError, "corrupted module block");
    }
    return Status::ok();
}

Status readEmitter(std::span<const u8> data, VfxEmitter& e) {
    Reader rd(data);
    Record r;
    while (rd.next(r)) {
        bool ok = true;
        u32 u = 0;
        switch (r.nameHash) {
        case H("name"): ok = readValue(r, e.name); break;
        case H("target"):
            ok = readValue(r, u) && u <= static_cast<u32>(SimTarget::Hybrid);
            e.target = static_cast<SimTarget>(u);
            break;
        case H("space"):
            ok = readValue(r, u) && u <= static_cast<u32>(SimSpace::World);
            e.space = static_cast<SimSpace>(u);
            break;
        case H("capacity"): ok = readValue(r, e.capacity); break;
        case H("seed"): ok = readValue(r, e.seed); break;
        case H("duration"): ok = readValue(r, e.duration); break;
        case H("looping"): ok = readValue(r, e.looping); break;
        case H("startDelay"): ok = readValue(r, e.startDelay); break;
        case H("localOffset"): ok = readValue(r, e.localOffset); break;
        case H("boundsRadius"): ok = readValue(r, e.boundsRadius); break;
        case H("maxEventsPerFrame"): ok = readValue(r, e.maxEventsPerFrame); break;
        case H("lod"): ok = r.tag == Tag::Block && readLod(r.data, e.lod); break;
        case H("module"): {
            if (r.tag != Tag::Block) {
                ok = false;
                break;
            }
            VfxModule m;
            Status s = readModule(r.data, m);
            if (!s) {
                return s;
            }
            e.graph.addModule(std::move(m));
            break;
        }
        default: break;
        }
        if (!ok) {
            return Status::error(StatusCode::ParseError, "emitter field type mismatch");
        }
    }
    return rd.failed() ? Status::error(StatusCode::ParseError, "corrupted emitter block") : Status::ok();
}

Status readFluid(std::span<const u8> data, FluidGridDesc& f) {
    Reader rd(data);
    Record r;
    while (rd.next(r)) {
        if (r.nameHash == H("target")) {
            u32 u = 0;
            if (!readValue(r, u) || u > static_cast<u32>(SimTarget::Hybrid)) {
                return Status::error(StatusCode::ParseError, "fluid target");
            }
            f.target = static_cast<SimTarget>(u);
            continue;
        }
        if (r.nameHash == H("source")) {
            FluidSource src;
            Reader srd(r.data);
            Record sr;
            while (srd.next(sr)) {
                bool matched = false;
                if (!readReflected(src, sr, matched)) {
                    return Status::error(StatusCode::ParseError, "fluid source field");
                }
            }
            f.sources.push_back(src);
            continue;
        }
        bool matched = false;
        if (!readReflected(f, r, matched)) {
            return Status::error(StatusCode::ParseError, "fluid field type mismatch");
        }
    }
    return rd.failed() ? Status::error(StatusCode::ParseError, "corrupted fluid block") : Status::ok();
}

} // namespace

Status CyNebyrBinaryCodec::encode(const VfxSystem& system, std::vector<u8>& out) const {
    CYN_TRACE_SCOPE("CyNebyr.CyNebyrBinaryCodec.encode");
    std::vector<u8> payload;
    Writer w(payload);
    w.field("name", system.name());
    for (const VfxEmitter& e : system.emitters()) {
        w.block("emitter", [&] {
            w.field("name", e.name);
            w.field("target", static_cast<u32>(e.target));
            w.field("space", static_cast<u32>(e.space));
            w.field("capacity", e.capacity);
            w.field("seed", e.seed);
            w.field("duration", e.duration);
            w.field("looping", e.looping);
            w.field("startDelay", e.startDelay);
            w.field("localOffset", e.localOffset);
            w.field("boundsRadius", e.boundsRadius);
            w.field("maxEventsPerFrame", e.maxEventsPerFrame);
            writeLod(w, e.lod);
            for (const VfxModule& m : e.graph.modules()) {
                w.block("module", [&] {
                    w.field("type", std::string(moduleName(m)));
                    std::visit([&](const auto& mod) { writeReflected(w, mod); }, m);
                });
            }
        });
    }
    for (const ExposedParam& p : system.params()) {
        w.block("param", [&] {
            w.field("name", p.name);
            w.field("value", p.value);
        });
    }
    for (const ParamBinding& b : system.bindings()) {
        w.block("binding", [&] {
            w.field("param", b.param);
            w.field("emitter", b.emitter);
            w.field("moduleIndex", b.moduleIndex);
            w.field("field", b.field);
        });
    }
    for (const FluidGridDesc& f : system.fluids()) {
        w.block("fluid", [&] {
            w.field("target", static_cast<u32>(f.target));
            writeReflected(w, f);
            for (const FluidSource& s : f.sources) {
                w.block("source", [&] { writeReflected(w, s); });
            }
        });
    }

    out.clear();
    Writer header(out);
    header.raw(kMagic, sizeof(kMagic));
    header.pod(kAssetFormatVersion);
    header.pod(u32{0});
    std::string_view view(reinterpret_cast<const char*>(payload.data()), payload.size());
    header.pod(cysokl::fnv1a64(view));
    header.raw(payload.data(), payload.size());
    return Status::ok();
}

Status CyNebyrBinaryCodec::decode(std::span<const u8> bytes, VfxSystem& out) const {
    CYN_TRACE_SCOPE("CyNebyr.CyNebyrBinaryCodec.decode");
    constexpr std::size_t kHeader = 4 + 4 + 4 + 8;
    if (bytes.size() < kHeader || std::memcmp(bytes.data(), kMagic, 4) != 0) {
        return Status::error(StatusCode::ParseError, "not a .cynebyr asset");
    }
    u32 version = 0;
    std::memcpy(&version, bytes.data() + 4, 4);
    if (version == 1) {
        return Status::error(StatusCode::VersionMismatch,
                             ".cynebyr format version 1 (CyNebyr 1.x: +Y up, metres) is no longer read; CyNebyr 2.0 "
                             "reads version 2 (Cyngine's frame and unit: +X forward, +Z up, cm): export the asset again");
    }
    if (version == 0 || version > kAssetFormatVersion) {
        return Status::error(StatusCode::VersionMismatch, "unsupported .cynebyr format version");
    }
    u64 hash = 0;
    std::memcpy(&hash, bytes.data() + 12, 8);
    const std::span<const u8> payload = bytes.subspan(kHeader);
    if (cysokl::fnv1a64(std::string_view(reinterpret_cast<const char*>(payload.data()), payload.size())) != hash) {
        return Status::error(StatusCode::ParseError, ".cynebyr payload hash mismatch");
    }

    VfxSystem system;
    Reader rd(payload);
    Record r;
    while (rd.next(r)) {
        switch (r.nameHash) {
        case H("name"): {
            std::string name;
            if (!readValue(r, name)) {
                return Status::error(StatusCode::ParseError, "system name");
            }
            system.setName(std::move(name));
            break;
        }
        case H("emitter"): {
            VfxEmitter e;
            e.graph.clear();
            Status s = readEmitter(r.data, e);
            if (!s) {
                return s;
            }
            system.addEmitter(std::move(e));
            break;
        }
        case H("param"): {
            ExposedParam p;
            Reader prd(r.data);
            Record pr;
            while (prd.next(pr)) {
                if (pr.nameHash == H("name") && !readValue(pr, p.name)) {
                    return Status::error(StatusCode::ParseError, "param name");
                }
                if (pr.nameHash == H("value") && !readValue(pr, p.value)) {
                    return Status::error(StatusCode::ParseError, "param value");
                }
            }
            system.exposeParam(p.name, p.value);
            break;
        }
        case H("binding"): {
            ParamBinding b;
            Reader brd(r.data);
            Record br;
            while (brd.next(br)) {
                bool ok = true;
                switch (br.nameHash) {
                case H("param"): ok = readValue(br, b.param); break;
                case H("emitter"): ok = readValue(br, b.emitter); break;
                case H("moduleIndex"): ok = readValue(br, b.moduleIndex); break;
                case H("field"): ok = readValue(br, b.field); break;
                default: break;
                }
                if (!ok) {
                    return Status::error(StatusCode::ParseError, "binding field");
                }
            }
            system.bindings().push_back(std::move(b));
            break;
        }
        case H("fluid"): {
            FluidGridDesc f;
            Status s = readFluid(r.data, f);
            if (!s) {
                return s;
            }
            system.addFluid(std::move(f));
            break;
        }
        default: break;
        }
    }
    if (rd.failed()) {
        return Status::error(StatusCode::ParseError, "truncated .cynebyr payload");
    }
    out = std::move(system);
    return Status::ok();
}

Status saveVfxSystem(const VfxSystem& system, const std::filesystem::path& path, const IVfxAssetCodec* codec) {
    CYN_TRACE_SCOPE("CyNebyr.saveVfxSystem");
    const CyNebyrBinaryCodec fallback;
    const IVfxAssetCodec& c = codec != nullptr ? *codec : fallback;
    std::vector<u8> bytes;
    Status s = c.encode(system, bytes);
    if (!s) {
        return s;
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        return Status::error(StatusCode::IoError, "cannot open file for writing");
    }
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return f ? Status::ok() : Status::error(StatusCode::IoError, "write failed");
}

Status loadVfxSystem(const std::filesystem::path& path, VfxSystem& out, const IVfxAssetCodec* codec,
                     const VfxLimits& limits) {
    CYN_TRACE_SCOPE("CyNebyr.loadVfxSystem");
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return Status::error(StatusCode::IoError, "cannot open file for reading");
    }
    std::vector<u8> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const CyNebyrBinaryCodec fallback;
    const IVfxAssetCodec& c = codec != nullptr ? *codec : fallback;
    VfxSystem loaded;
    Status s = c.decode(bytes, loaded);
    if (s) {
        s = checkLimits(loaded, limits);
    }
    if (!s) {
        return s;
    }
    out = std::move(loaded);
    return s;
}

} // namespace cynebyr
