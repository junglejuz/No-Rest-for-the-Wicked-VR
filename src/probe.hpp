// Live inspection of the game's Unity objects (command.txt only; nothing here runs in normal play).
// Included inside main.cpp's anonymous namespace.
static Il2CppArray* FindAll(Il2CppClass* c) {
    static const MethodInfo* m = nullptr;
    if (!m) {
        Il2CppClass* r = Core("UnityEngine", "Resources");
        m = r ? FindMethod(r, "FindObjectsOfTypeAll", 1, "System.Type") : nullptr;
        if (!m) { rlog::Write("PROBE FindObjectsOfTypeAll missing"); return nullptr; }
    }
    if (!c || !g_il2cpp.class_get_type || !g_il2cpp.type_get_object) return nullptr;
    void* a[1] = { g_il2cpp.type_get_object(g_il2cpp.class_get_type(c)) };
    return reinterpret_cast<Il2CppArray*>(InvokeRetObj(m, nullptr, a));
}
static Il2CppObject** ArrData(Il2CppArray* a) { return reinterpret_cast<Il2CppObject**>(a + 1); }
static Il2CppClass* AnyClass(const std::string& n) {
    Il2CppClass* c = Core("UnityEngine", n.c_str());
    return c ? c : g_il2cpp.FindClassAnywhere(nullptr, n.c_str());
}
static std::string PathOf(Il2CppObject* comp) {
    static const MethodInfo* mPar = FindMethod(g_u.cTransform, "get_parent", 0);
    std::string s = GetObjName(comp);
    Il2CppObject* t = InvokeRetObj(g_u.mCompGetTransform, comp, nullptr);
    for (int i = 0; i < 6 && t && mPar; i++) {
        t = InvokeRetObj(mPar, t, nullptr);
        if (!IsUnityObjAlive(t)) break;
        s = GetObjName(t) + "/" + s;
    }
    return s;
}
static bool WorldPos(Il2CppObject* comp, Vec3& p) {
    Il2CppObject* t = InvokeRetObj(g_u.mCompGetTransform, comp, nullptr);
    return IsUnityObjAlive(t) && InvokeRetValue(g_u.mTransGetPosition, t, nullptr, p);
}
static std::string FieldText(uint8_t* base, FieldInfo* f) {
    std::string t = g_il2cpp.TypeName(g_il2cpp.field_get_type(f));
    uint8_t* p = base + g_il2cpp.field_get_offset(f);
    char b[420]; const float* v = (const float*)p;
    if (t == "System.Single") snprintf(b, sizeof b, "%.5g", *v);
    else if (t == "System.Boolean") snprintf(b, sizeof b, "%d", *p);
    else if (t == "System.Int32" || t == "System.UInt32") snprintf(b, sizeof b, "%d", *(int*)p);
    else if (t == "UnityEngine.Vector2") snprintf(b, sizeof b, "(%.5g %.5g)", v[0], v[1]);
    else if (t == "UnityEngine.Vector3" || t == "Unity.Mathematics.float3") snprintf(b, sizeof b, "(%.4f %.4f %.4f)", v[0], v[1], v[2]);
    else if (t == "UnityEngine.Vector4" || t == "UnityEngine.Quaternion" || t == "Unity.Mathematics.float4") snprintf(b, sizeof b, "(%.4f %.4f %.4f %.4f)", v[0], v[1], v[2], v[3]);
    else if (t == "UnityEngine.Matrix4x4" || t == "Unity.Mathematics.float4x4") {
        int o = 0; for (int r = 0; r < 4; r++) o += snprintf(b + o, sizeof b - o, "[%.4f %.4f %.4f %.4f]", v[r], v[r + 4], v[r + 8], v[r + 12]);
    } else return "";
    return t.substr(t.rfind('.') + 1) + " " + b;
}
static void DumpFields(Il2CppObject* o, Il2CppObject* other = nullptr) {
    if (!o) return;
    void* it = nullptr;
    while (FieldInfo* f = g_il2cpp.class_get_fields(o->klass, &it)) {
        if (g_il2cpp.field_get_flags(f) & 0x10) continue;
        std::string a = FieldText((uint8_t*)o, f);
        if (a.empty()) continue;
        std::string b = other ? FieldText((uint8_t*)other, f) : "";
        rlog::Write("FIELD %s = %s%s%s", g_il2cpp.field_get_name(f), a.c_str(), other ? (a == b ? "   (same)" : "   RIGHT ") : "", (other && a != b) ? b.c_str() : "");
    }
}
struct BoundsV { Vec3 c, e; };
static Vec3 g_prCam{}, g_prF{}, g_prR{}, g_prU{};
static void ListRenderers(const std::string& sub, int setTo) {
    Il2CppClass* cr = Core("UnityEngine", "Renderer");
    const MethodInfo *mB = FindMethod(cr, "get_bounds", 0), *mE = FindMethod(cr, "get_enabled", 0), *mS = FindMethod(cr, "set_enabled", 1), *mV = FindMethod(cr, "get_isVisible", 0);
    Il2CppArray* a = FindAll(cr);
    if (!a) { rlog::Write("PROBE no renderer array"); return; }
    int shown = 0, hit = 0;
    struct Row { float d; std::string s; }; std::vector<Row> rows;
    for (uintptr_t i = 0; i < a->max_length; i++) {
        Il2CppObject* o = ArrData(a)[i];
        if (!IsUnityObjAlive(o)) continue;
        bool vis = false; if (mV) InvokeRetValue(mV, o, nullptr, vis);
        if (setTo < 0 && !vis && mV) continue;
        std::string n = PathOf(o), k = g_il2cpp.class_get_name(o->klass);
        if (sub != "*" && n.find(sub) == std::string::npos && k.find(sub) == std::string::npos) continue;
        hit++;
        if (setTo >= 0 && mS) { bool v = setTo != 0; void* p[1] = { &v }; InvokeVoid(mS, o, p); continue; }
        BoundsV b{}; if (mB) InvokeRetValue(mB, o, nullptr, b);
        bool en = false; if (mE) InvokeRetValue(mE, o, nullptr, en);
        Vec3 d{ b.c.x - g_prCam.x, b.c.y - g_prCam.y, b.c.z - g_prCam.z };
        float z = d.x * g_prF.x + d.y * g_prF.y + d.z * g_prF.z, x = d.x * g_prR.x + d.y * g_prR.y + d.z * g_prR.z, y = d.x * g_prU.x + d.y * g_prU.y + d.z * g_prU.z;
        char t[512]; snprintf(t, sizeof t, "%s [%s] en=%d c=(%.1f %.2f %.1f) half=(%.1f %.2f %.1f) depth=%.1f x/z=%.2f y/z=%.2f", n.c_str(), k.c_str(), en, b.c.x, b.c.y, b.c.z, b.e.x, b.e.y, b.e.z, z, x / z, y / z);
        rows.push_back({ z, t });
    }
    std::sort(rows.begin(), rows.end(), [](const Row& p, const Row& q) { return p.d < q.d; });
    for (auto& r : rows) { if (shown++ >= 400) break; rlog::Write("REND %s", r.s.c_str()); }
    rlog::Write("PROBE renderers '%s': %d matched of %llu%s", sub.c_str(), hit, (unsigned long long)a->max_length, setTo >= 0 ? (setTo ? " -> on" : " -> off") : "");
}
// everything about renderers whose path contains sub, drawn or not
static void ExplainRenderers(const std::string& sub) {
    Il2CppClass *cr = Core("UnityEngine", "Renderer"), *cc = Core("UnityEngine", "Component"), *cg = Core("UnityEngine", "GameObject"), *cf = Core("UnityEngine", "MeshFilter");
    static const char* gb[] = { "get_enabled", "get_isVisible", "get_forceRenderingOff", "get_isPartOfStaticBatch", "get_allowOcclusionWhenDynamic" };
    const MethodInfo *mGo = FindMethod(cc, "get_gameObject", 0), *mAct = FindMethod(cg, "get_activeInHierarchy", 0), *mSelf = FindMethod(cg, "get_activeSelf", 0), *mLay = FindMethod(cg, "get_layer", 0), *mMat = FindMethod(cr, "get_sharedMaterial", 0), *mRl = FindMethod(cr, "get_renderingLayerMask", 0);
    Il2CppArray* a = FindAll(cr); if (!a) return;
    int shown = 0, n = 0, act = 0, en = 0, vis = 0; (void)cf;
    for (uintptr_t i = 0; i < a->max_length; i++) {
        Il2CppObject* o = ArrData(a)[i]; if (!IsUnityObjAlive(o)) continue;
        std::string p = PathOf(o); if (sub != "*" && p.find(sub) == std::string::npos) continue;
        n++; std::string t; bool v[5] = {};
        for (int k = 0; k < 5; k++) { const MethodInfo* m = FindMethod(cr, gb[k], 0); if (m) InvokeRetValue(m, o, nullptr, v[k]); t += std::string(" ") + (gb[k] + 4) + "=" + (v[k] ? "1" : "0"); }
        Il2CppObject* go = InvokeRetObj(mGo, o, nullptr); bool ah = false, as = false; int lay = -1; uint32_t rl = 0;
        if (IsUnityObjAlive(go)) { InvokeRetValue(mAct, go, nullptr, ah); InvokeRetValue(mSelf, go, nullptr, as); InvokeRetValue(mLay, go, nullptr, lay); }
        if (mRl) InvokeRetValue(mRl, o, nullptr, rl);
        Il2CppObject* mat = InvokeRetObj(mMat, o, nullptr);
        act += ah; en += v[0]; vis += v[1];
        if (shown++ < 40) rlog::Write("EXPL %s |%s active=%d/%d layer=%d rlm=%x mat=%s", p.c_str(), t.c_str(), as, ah, lay, rl, IsUnityObjAlive(mat) ? GetObjName(mat).c_str() : "-");
    }
    rlog::Write("PROBE explain '%s': %d objects, active %d, enabled %d, visible %d", sub.c_str(), n, act, en, vis);
}
static void ListObjects(const std::string& cls, bool fields) {
    Il2CppClass* c = AnyClass(cls);
    Il2CppArray* a = FindAll(c);
    if (!a) { rlog::Write("PROBE objects %s: class %p, none", cls.c_str(), c); return; }
    rlog::Write("PROBE objects %s: %llu", cls.c_str(), (unsigned long long)a->max_length);
    for (uintptr_t i = 0; i < a->max_length && i < 60; i++) {
        Il2CppObject* o = ArrData(a)[i];
        if (!IsUnityObjAlive(o)) continue;
        Vec3 p{}; bool hp = WorldPos(o, p);
        rlog::Write("OBJ %llu %s pos=(%.2f %.2f %.2f)%s", (unsigned long long)i, PathOf(o).c_str(), p.x, p.y, p.z, hp ? "" : "?");
        if (fields && i < 6) DumpFields(o);
    }
}
// call <Class> <method> [value] on every live instance (static if none) - bool / int / float argument by the method's own type
static void CallMethod(const std::string& cls, const std::string& meth, const std::string& val) {
    Il2CppClass* c = AnyClass(cls);
    const MethodInfo* m = c ? FindMethod(c, meth.c_str(), val.empty() ? 0 : 1) : nullptr;
    if (!m) { rlog::Write("PROBE call %s.%s not found", cls.c_str(), meth.c_str()); return; }
    float fv = (float)atof(val.c_str()); int iv = atoi(val.c_str()); bool bv = iv != 0; float v2[2] = {}; sscanf_s(val.c_str(), "%f,%f", &v2[0], &v2[1]);
    void* arg = nullptr;
    if (!val.empty()) { std::string t = g_il2cpp.TypeName(g_il2cpp.method_get_param(m, 0)); arg = t == "System.Single" ? (void*)&fv : t == "System.Boolean" ? (void*)&bv : t == "UnityEngine.Vector2" ? (void*)v2 : (void*)&iv; }
    void* a[1] = { arg };
    Il2CppArray* all = FindAll(c); int n = 0;
    if (all) for (uintptr_t i = 0; i < all->max_length; i++) { Il2CppObject* o = ArrData(all)[i]; if (IsUnityObjAlive(o)) n += InvokeVoid(m, o, val.empty() ? nullptr : a); }
    rlog::Write("PROBE call %s.%s(%s): %d instances", cls.c_str(), meth.c_str(), val.c_str(), n);
}
// ancestors of the first renderer whose path contains sub: active flags + every component's class
static void Ancestors(const std::string& sub) {
    Il2CppClass *cr = Core("UnityEngine", "Renderer"), *cc = Core("UnityEngine", "Component"), *cg = Core("UnityEngine", "GameObject");
    const MethodInfo *mGo = FindMethod(cc, "get_gameObject", 0), *mSelf = FindMethod(cg, "get_activeSelf", 0), *mPar = FindMethod(g_u.cTransform, "get_parent", 0), *mGc = FindMethod(cg, "GetComponents", 1, "System.Type");
    Il2CppArray* a = FindAll(cr); if (!a) return;
    for (uintptr_t i = 0; i < a->max_length; i++) {
        Il2CppObject* o = ArrData(a)[i]; if (!IsUnityObjAlive(o) || PathOf(o).find(sub) == std::string::npos) continue;
        Il2CppObject* t = InvokeRetObj(g_u.mCompGetTransform, o, nullptr);
        for (int d = 0; d < 20 && IsUnityObjAlive(t); d++, t = InvokeRetObj(mPar, t, nullptr)) {
            Il2CppObject* go = InvokeRetObj(mGo, t, nullptr); bool as = false; InvokeRetValue(mSelf, go, nullptr, as);
            std::string cs;
            if (mGc) { void* ga[1] = { g_il2cpp.type_get_object(g_il2cpp.class_get_type(cc)) }; auto* arr = reinterpret_cast<Il2CppArray*>(InvokeRetObj(mGc, go, ga));
                if (arr) for (uintptr_t k = 0; k < arr->max_length; k++) if (ArrData(arr)[k]) cs += std::string(" ") + g_il2cpp.class_get_name(ArrData(arr)[k]->klass); }
            rlog::Write("ANC %d '%s' activeSelf=%d:%s", d, GetObjName(go).c_str(), as, cs.c_str());
        }
        return;
    }
    rlog::Write("ANC '%s' none", sub.c_str());
}
// canv <sub> [factor]: every canvas whose path contains sub: how it is sized; with a factor, writes Canvas.scaleFactor directly
static void Canvases(const std::string& sub, float set) {
    Il2CppClass *cv = g_il2cpp.FindClassAnywhere("UnityEngine", "Canvas"), *cs = g_il2cpp.FindClassAnywhere("UnityEngine.UI", "CanvasScaler"), *cb = Core("UnityEngine", "Behaviour"), *cc = Core("UnityEngine", "Component"), *ct = Core("UnityEngine", "Transform");
    const MethodInfo *mSf = FindMethod(cv, "get_scaleFactor", 0), *mSet = FindMethod(cv, "set_scaleFactor", 1), *mRoot = FindMethod(cv, "get_isRootCanvas", 0), *mMode = FindMethod(cv, "get_renderMode", 0), *mDs = FindMethod(cv, "get_renderingDisplaySize", 0), *mAe = FindMethod(cb, "get_isActiveAndEnabled", 0), *mLs = FindMethod(ct, "get_lossyScale", 0), *mCam = FindMethod(cv, "get_worldCamera", 0);
    Il2CppArray *a = FindAll(cv), *b = cs ? FindAll(cs) : nullptr; int n = 0;
    auto fld = [&](Il2CppObject* o, const char* nm) { FieldInfo* f = g_il2cpp.class_get_field_from_name(cs, nm); return f ? (uint8_t*)o + g_il2cpp.field_get_offset(f) : nullptr; };
    if (a) for (uintptr_t i = 0; i < a->max_length; i++) {
        Il2CppObject* o = ArrData(a)[i]; if (!IsUnityObjAlive(o)) continue;
        std::string p = PathOf(o); if (sub != "*" && p.find(sub) == std::string::npos) continue;
        if (set > 0) { void* v[1] = { &set }; InvokeVoid(mSet, o, v); }
        float sf = 0; bool root = false, act = false; int mode = -1; float ds[2] = {}; Vec3 ls{};
        InvokeRetValue(mSf, o, nullptr, sf); InvokeRetValue(mRoot, o, nullptr, root); InvokeRetValue(mMode, o, nullptr, mode); InvokeRetValue(mAe, o, nullptr, act);
        if (mDs) InvokeRetValue(mDs, o, nullptr, ds);
        Il2CppObject *t = InvokeRetObj(g_u.mCompGetTransform, o, nullptr), *cam = mCam ? InvokeRetObj(mCam, o, nullptr) : nullptr; if (t && mLs) InvokeRetValue(mLs, t, nullptr, ls);
        char z[200] = " no scaler";
        if (b) for (uintptr_t k = 0; k < b->max_length; k++) { Il2CppObject* q = ArrData(b)[k]; if (!IsUnityObjAlive(q) || InvokeRetObj(g_u.mCompGetTransform, q, nullptr) != t) continue;
            bool se = false; InvokeRetValue(mAe, q, nullptr, se); auto* r = (float*)fld(q, "m_ReferenceResolution"); auto *pv = (float*)fld(q, "m_PrevScaleFactor"), *mw = (float*)fld(q, "m_MatchWidthOrHeight"); auto *md = (int*)fld(q, "m_UiScaleMode"), *sm = (int*)fld(q, "m_ScreenMatchMode");
            snprintf(z, sizeof z, " scaler on=%d mode=%d ref=%.0fx%.0f match=%d/%.1f prev=%.3f [%s]", se, md ? *md : -1, r ? r[0] : 0, r ? r[1] : 0, sm ? *sm : -1, mw ? *mw : 0, pv ? *pv : 0, g_il2cpp.class_get_name(q->klass)); }
        if (n++ < 60) rlog::Write("CANV %s act=%d root=%d mode=%d sf=%.3f disp=%.0fx%.0f lossy=%.4f cam=%s%s", p.c_str(), act, root, mode, sf, ds[0], ds[1], ls.x, IsUnityObjAlive(cam) ? GetObjName(cam).c_str() : "-", z);
    }
    rlog::Write("CANV %d", n);
}
static void ProbeCommand(const std::string& cmd) {
    std::istringstream is(cmd); std::string op, a, b, v; is >> op >> a >> b >> v;
    if (op == "rend") ListRenderers(a.empty() ? "*" : a, -1);
    else if (op == "rendwhy") ExplainRenderers(a);
    else if (op == "rendanc") Ancestors(a);
    else if (op == "rendset") ListRenderers(a, atoi(b.c_str()));
    else if (op == "objs") ListObjects(a, false);
    else if (op == "objf") ListObjects(a, true);
    else if (op == "call") CallMethod(a, b, v);
    else if (op == "canv") Canvases(a.empty() ? "*" : a, (float)atof(b.c_str()));
    else if (op == "viewfields") DumpFields(g_eyeView[0], g_eyeView[1]);
}
