// The entry points glad receives when the GL calls run on a thread of their own (VkGlQueue.h).
// Included by VkGlEntry.cpp, inside its unnamed namespace, after the X_ functions and Timed.
// A call not in kQueued is Synced: it waits for the worker and runs where it was made.

CommandQueue g_queue;
State        g_made;  // the state as the calls made so far leave it: what a glGet answers from
bool         g_profileCalls = false;
// What glGetTexLevelParameteriv last said of a texture (asked every frame): forgotten at any call that
// could change one.
struct TextureFact {
    GLuint texture;
    GLenum target;
    GLint  level;
    GLenum what;
    GLint  value;
};
std::vector<TextureFact> g_facts;

// What made the calling thread wait, for the lines at exit.
std::unordered_map<const void*, std::pair<const char*, uint64_t>> g_syncs;  // by an entry point's slot
double                g_syncMs = 0.0, g_frameWaitMs = 0.0;
uint64_t              g_presentsAsked = 0;
std::atomic<uint64_t> g_presentsDone{0};
uint32_t              g_sentSite = 0;  // the last SendSite's

// f(a) in its turn among the calls.
template <auto f, class A>
void RunQueued(A a) {
    if (g_queue.On()) *static_cast<A*>(g_queue.Push([](void* p) { f(*static_cast<A*>(p)); }, sizeof(A))) = a;
    else f(a);
}

template <auto F>
constexpr bool kTakesImage = false;
template <>
constexpr bool kTakesImage<&X_glTexImage2D> = true;
template <>
constexpr bool kTakesImage<&X_glTexImage3D> = true;
template <>
constexpr bool kTakesImage<&X_glTexStorage2D> = true;
template <>
constexpr bool kTakesImage<&X_glTexStorage3D> = true;
template <>
constexpr bool kTakesImage<&X_glCompressedTexImage2D> = true;
template <>
constexpr bool kTakesImage<&X_glRenderbufferStorage> = true;
template <auto F>
constexpr bool kTakesBuffer = false;
template <>
constexpr bool kTakesBuffer<&X_glBufferData> = true;

void SetSite(uint32_t site) { g_site = site; }

// Before a call that may take video memory: who makes it. (Of glBufferData, which fills changing buffers every frame,
// those that stay and those of a megabyte or more.)
template <auto F, class... A>
void SendSite(const A&... a) {
    uint32_t site = 0;
    if constexpr (kTakesImage<F>) {
        site = perf::CallSites::Here();
    } else if constexpr (kTakesBuffer<F>) {
        const auto [target, size, data, usage] = std::tuple(a...);
        if (usage == GL_STATIC_DRAW || size >= (1 << 20)) site = perf::CallSites::Here();
    } else {
        return;
    }
    if (site != g_sentSite) RunQueued<&SetSite>(g_sentSite = site);
}

// The wait, and inside it the call that asked.
void LogAnswerWait(const char* call, std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to) {
    using perf::FrameLog;
    FrameLog& log = FrameLog::Get();
    log.Cpu("vk: wait for an answer", FrameLog::Nanoseconds(from), FrameLog::Nanoseconds(to));
    if (call) log.Cpu(call, FrameLog::Nanoseconds(from), FrameLog::Nanoseconds(to));
}

template <auto F>
struct Synced;
template <class R, class... A, R(APIENTRY* F)(A...)>
struct Synced<F> {
    static R APIENTRY Call(A... a) {
        SendSite<F>(a...);
        const auto t0 = std::chrono::steady_clock::now();
        g_queue.Drain();
        auto& [name, times] = g_syncs[&Timed<F>::slot];
        ++times;
        // A synchronous entry point may wait for the device after draining the worker.
        struct Same {
            const char* call;
            std::chrono::steady_clock::time_point start;
            ~Same() {
                const auto end = std::chrono::steady_clock::now();
                g_syncMs += std::chrono::duration<double, std::milli>(end - start).count();
                if (end - start > std::chrono::microseconds(20)) LogAnswerWait(call, start, end);
                g_made = g->st;
                g_facts.clear();
            }
        } same{name, t0};
        return g_profileCalls ? Timed<F>::Call(a...) : F(a...);
    }
};

template <auto F>
struct Queued;
template <class... A, void(APIENTRY* F)(A...)>
struct Queued<F> {
    using Args = std::tuple<A...>;
    static void          Run(void* p) { std::apply(g_profileCalls ? &Timed<F>::Call : F, *static_cast<Args*>(p)); }
    static void APIENTRY Call(A... a) {
        SendSite<F>(a...);
        new (g_queue.Push(&Run, sizeof(Args))) Args(a...);
    }
};

// A call that sets state a glGet asks for: noted at once, carried out in its turn.
template <auto F, auto Note>
struct Noted;
template <class... A, void(APIENTRY* F)(A...), auto Note>
struct Noted<F, Note> {
    static void APIENTRY Call(A... a) {
        Note(g_made, a...);
        Queued<F>::Call(a...);
    }
};

// F(data, a...) on the worker, with a copy of the `bytes` at `data`. False: too large for the ring.
template <auto F, class... A>
bool PushWith(const void* data, size_t bytes, A... a) {
    struct Args {
        std::tuple<A...> a;
        bool             data;
    };
    constexpr size_t kAt = (sizeof(Args) + 15) & ~size_t{15};
    void*            p   = g_queue.Push(
        [](void* q) {
            Args&       c = *static_cast<Args*>(q);
            const void* d = c.data ? static_cast<uint8_t*>(q) + ((sizeof(Args) + 15) & ~size_t{15}) : nullptr;
            std::apply([d](A... b) { F(d, b...); }, c.a);
        },
        kAt + (data ? bytes : 0));
    if (!p) return false;
    new (p) Args{std::tuple<A...>(a...), data != nullptr};
    if (data) std::memcpy(static_cast<uint8_t*>(p) + kAt, data, bytes);
    return true;
}

template <auto F, class... A>
void RunTimed(A... a) {
    if (g_profileCalls) Timed<F>::Call(a...);
    else F(a...);
}

void R_BufferData(const void* d, GLenum t, GLsizeiptr n, GLenum u) { RunTimed<&X_glBufferData>(t, n, d, u); }
void APIENTRY Q_glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    SendSite<&X_glBufferData>(target, size, data, usage);
    if (!PushWith<&R_BufferData>(data, static_cast<size_t>(std::max<GLsizeiptr>(size, 0)), target, size, usage))
        Synced<&X_glBufferData>::Call(target, size, data, usage);
}
void R_BufferSubData(const void* d, GLenum t, GLintptr o, GLsizeiptr n) { RunTimed<&X_glBufferSubData>(t, o, n, d); }
void APIENTRY Q_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    if (!data || size <= 0) return;
    if (!PushWith<&R_BufferSubData>(data, static_cast<size_t>(size), target, offset, size)) Synced<&X_glBufferSubData>::Call(target, offset, size, data);
}
template <auto F, class T, int N>
struct QueuedUniform {
    static void          Run(const void* d, GLint l, GLsizei n) { RunTimed<F>(l, n, static_cast<const T*>(d)); }
    static void APIENTRY Call(GLint l, GLsizei n, const T* v) {
        if (n > 0 && v && !PushWith<&Run>(v, sizeof(T) * N * static_cast<size_t>(n), l, n)) Synced<F>::Call(l, n, v);
    }
};
template <auto F, int N>
struct QueuedMatrix {
    static void          Run(const void* d, GLint l, GLsizei n, GLboolean t) { RunTimed<F>(l, n, t, static_cast<const GLfloat*>(d)); }
    static void APIENTRY Call(GLint l, GLsizei n, GLboolean transpose, const GLfloat* v) {
        if (n > 0 && v && !PushWith<&Run>(v, sizeof(GLfloat) * N * static_cast<size_t>(n), l, n, transpose)) Synced<F>::Call(l, n, transpose, v);
    }
};
void R_DrawBuffers(const void* d, GLsizei n) { RunTimed<&X_glDrawBuffers>(n, static_cast<const GLenum*>(d)); }
void APIENTRY Q_glDrawBuffers(GLsizei n, const GLenum* bufs) { PushWith<&R_DrawBuffers>(bufs, sizeof(GLenum) * static_cast<size_t>(std::max(n, 0)), n); }
void R_ClearBufferfv(const void* d, GLenum b, GLint i) { RunTimed<&X_glClearBufferfv>(b, i, static_cast<const GLfloat*>(d)); }
void APIENTRY Q_glClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* value) {
    PushWith<&R_ClearBufferfv>(value, sizeof(GLfloat) * (buffer == GL_COLOR ? 4 : 1), buffer, drawbuffer);
}
// A picture without data only makes room. (With it: its size depends on the packing state.)
void APIENTRY Q_glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void* data) {
    g_facts.clear();
    if (data) Synced<&X_glTexImage2D>::Call(target, level, ifmt, w, h, border, format, type, data);
    else Queued<&X_glTexImage2D>::Call(target, level, ifmt, w, h, border, format, type, data);
}
void APIENTRY Q_glTexImage3D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLsizei d, GLint border, GLenum format, GLenum type, const void* data) {
    g_facts.clear();
    if (data) Synced<&X_glTexImage3D>::Call(target, level, ifmt, w, h, d, border, format, type, data);
    else Queued<&X_glTexImage3D>::Call(target, level, ifmt, w, h, d, border, format, type, data);
}

void R_TexSubImage2D(const void* d, GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum k) {
    RunTimed<&X_glTexSubImage2D>(t, l, x, y, w, h, f, k, d);
}
void APIENTRY Q_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* data) {
    if (!data || w <= 0 || h <= 0) return;
    if (g_made.pixelUnpackBuffer) return Synced<&X_glTexSubImage2D>::Call(target, level, x, y, w, h, format, type, data);
    const size_t bytes = ClientImageBytes(g_made, format, type, w, static_cast<size_t>(h));
    if (!PushWith<&R_TexSubImage2D>(data, bytes, target, level, x, y, w, h, format, type))
        Synced<&X_glTexSubImage2D>::Call(target, level, x, y, w, h, format, type, data);
}

void R_CompressedSubImage(const void* data, GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLsizei size) {
    RunTimed<&X_glCompressedTexSubImage2D>(target, level, x, y, w, h, format, size, data);
}
void APIENTRY Q_glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLsizei size,
                                         const void* data) {
    if (w <= 0 || h <= 0 || size <= 0) return;
    static const bool enabled = [] {
        const char* setting = std::getenv("SE_VK_QUEUE_COMPRESSED");
        return !setting || setting[0] != '0';
    }();
    if (perf::FrameLog::Detail()) perf::FrameLog::Get().Note("compressed mip bytes", size);
    if (!enabled) return Synced<&X_glCompressedTexSubImage2D>::Call(target, level, x, y, w, h, format, size, data);
    if (g_made.pixelUnpackBuffer)
        return Queued<&X_glCompressedTexSubImage2D>::Call(target, level, x, y, w, h, format, size, data);
    if (!data) return;

    // The caller can release the mip immediately. Keep whole BC rows together in queue-owned storage.
    constexpr size_t room = CommandQueue::MaxPayload() - 128;  // leave space for PushWith's arguments and padding
    const size_t row = ((static_cast<size_t>(w) + 3) / 4) * FormatFor(format).block;
    const size_t rows = (static_cast<size_t>(h) + 3) / 4;
    if (!row || row > room || row * rows != static_cast<size_t>(size) || y < 0 || y > INT_MAX - h)
        return Synced<&X_glCompressedTexSubImage2D>::Call(target, level, x, y, w, h, format, size, data);
    const size_t perCall = room / row;
    for (size_t first = 0; first < rows; first += perCall) {
        const size_t count = std::min(perCall, rows - first);
        const GLint top = static_cast<GLint>(first * 4);
        const GLsizei height = static_cast<GLsizei>(std::min(count * 4, static_cast<size_t>(h - top)));
        const GLsizei bytes = static_cast<GLsizei>(count * row);
        const auto* src = static_cast<const uint8_t*>(data) + first * row;
        if (!PushWith<&R_CompressedSubImage>(src, bytes, target, level, x, y + top, w, height, format, bytes))
            Synced<&X_glCompressedTexSubImage2D>::Call(target, level, x, y + top, w, height, format, bytes, src);
    }
}

GLuint BoundOf(const State& s, GLenum target) {
    const State::Unit& u = s.units[s.activeUnit];
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) return u.texCube;
    switch (target) {
        case GL_TEXTURE_2D: return u.tex2D;
        case GL_TEXTURE_2D_ARRAY: return u.tex2DArray;
        case GL_TEXTURE_3D: return u.tex3D;
        case GL_TEXTURE_CUBE_MAP: return u.texCube;
        case GL_TEXTURE_CUBE_MAP_ARRAY: return u.texCubeArray;
        default: return 0;
    }
}
void APIENTRY Q_glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint* v) {
    if (!v) return;
    const GLuint texture = BoundOf(g_made, target);
    for (const TextureFact& f : g_facts)
        if (texture && f.texture == texture && f.target == target && f.level == level && f.what == pname) {
            *v = f.value;
            return;
        }
    std::vector<TextureFact> kept = std::move(g_facts);  // (asking changes nothing)
    Synced<&X_glGetTexLevelParameteriv>::Call(target, level, pname, v);
    g_facts = std::move(kept);
    if (texture && g_facts.size() < 64) g_facts.push_back({texture, target, level, pname, *v});
}

// What only the backend's objects know is asked of them; the rest is in g_made.
bool InObjects(GLenum pname) {
    switch (pname) {
        case GL_ELEMENT_ARRAY_BUFFER_BINDING: case GL_PIXEL_UNPACK_BUFFER_BINDING: case GL_DRAW_BUFFER: case GL_DRAW_BUFFER0: case GL_READ_BUFFER:
        case 0x9047: case 0x9048: case 0x9049: return true;
        default: return false;
    }
}
void APIENTRY Q_glGetIntegerv(GLenum pname, GLint* v) {
    if (!v) return;
    if (InObjects(pname) || !GetInts(g_made, pname, v)) Synced<&X_glGetIntegerv>::Call(pname, v);
}
void APIENTRY Q_glGetFloatv(GLenum pname, GLfloat* v) {
    if (!v) return;
    if (InObjects(pname) || !GetFloats(g_made, pname, v)) Synced<&X_glGetFloatv>::Call(pname, v);
}
void APIENTRY Q_glGetBooleanv(GLenum pname, GLboolean* v) {
    GLint iv[4] = {0, 0, 0, 0};
    if (!v) return;
    if (InObjects(pname) || !GetInts(g_made, pname, iv)) return Synced<&X_glGetBooleanv>::Call(pname, v);
    for (int i = 0; i < (pname == GL_COLOR_WRITEMASK ? 4 : 1); ++i) v[i] = iv[i] ? GL_TRUE : GL_FALSE;
}
GLboolean APIENTRY Q_glIsEnabled(GLenum cap) { return GetCap(g_made, cap) ? GL_TRUE : GL_FALSE; }

// Where a program's uniforms are, as first asked: the same names are asked every frame.
struct NameHash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
};
std::unordered_map<GLuint, std::unordered_map<std::string, GLint, NameHash, std::equal_to<>>> g_places;
GLint APIENTRY Q_glGetUniformLocation(GLuint program, const GLchar* name) {
    if (!name) return -1;
    auto&      places = g_places[program];
    const auto it     = places.find(std::string_view(name));
    if (it != places.end()) return it->second;
    const GLint at = Synced<&X_glGetUniformLocation>::Call(program, name);
    places.emplace(name, at);
    return at;
}
void APIENTRY Q_glLinkProgram(GLuint program) {
    g_places.erase(program);
    Synced<&X_glLinkProgram>::Call(program);
}
void APIENTRY Q_glDeleteProgram(GLuint program) {
    g_places.erase(program);
    Synced<&X_glDeleteProgram>::Call(program);
}

// A query's answer is handed over by the worker once it is known (PublishQuery), told from an older
// one by how often the query was asked. Not there yet: not available.
std::mutex                                                g_answersLock;
std::unordered_map<GLuint, std::pair<uint32_t, uint64_t>> g_answers;  // a query's uses, its answer
std::unordered_map<GLuint, uint32_t>                      g_asked;
GLuint                                                    g_openQuery = 0;

void APIENTRY Q_glQueryCounter(GLuint id, GLenum target) {
    ++g_asked[id];
    Queued<&X_glQueryCounter>::Call(id, target);
}
void APIENTRY Q_glBeginQuery(GLenum target, GLuint id) {
    if (target != GL_SAMPLES_PASSED && target != GL_ANY_SAMPLES_PASSED && target != GL_ANY_SAMPLES_PASSED_CONSERVATIVE)
        return Synced<&X_glBeginQuery>::Call(target, id);
    if (!g_openQuery) g_openQuery = id;
    Queued<&X_glBeginQuery>::Call(target, id);
}
void APIENTRY Q_glEndQuery(GLenum target) {
    if (g_openQuery) ++g_asked[g_openQuery];
    g_openQuery = 0;
    Queued<&X_glEndQuery>::Call(target);
}
// Only the caller hands out names. QueryObj creates the worker's record on first use.
// Retire its answer on the worker too, after the last possible PublishQuery for that name.
void APIENTRY Q_glGenQueries(GLsizei n, GLuint* names) {
    if (!names) return;
    for (GLsizei i = 0; i < n; ++i) names[i] = g->nextQuery++;
}
void R_DeleteQueries(const void* data, GLsizei n) {
    const auto* names = static_cast<const GLuint*>(data);
    RunTimed<&X_glDeleteQueries>(n, names);
    std::lock_guard lock(g_answersLock);
    for (GLsizei i = 0; i < n; ++i) g_answers.erase(names[i]);
}
void APIENTRY Q_glDeleteQueries(GLsizei n, const GLuint* names) {
    if (n <= 0 || !names) return;
    if (!PushWith<&R_DeleteQueries>(names, sizeof(GLuint) * static_cast<size_t>(n), n)) {
        Synced<&X_glDeleteQueries>::Call(n, names);
        std::lock_guard lock(g_answersLock);
        for (GLsizei i = 0; i < n; ++i) g_answers.erase(names[i]);
    }
    for (GLsizei i = 0; i < n; ++i) {
        if (g_openQuery == names[i]) g_openQuery = 0;
        g_asked.erase(names[i]);
    }
}
template <auto F, class T>
struct QueuedAnswer {
    static void APIENTRY Call(GLuint id, GLenum pname, T* v) {
        if (!v) return;
        {
            std::lock_guard lock(g_answersLock);
            const auto      a = g_answers.find(id);
            if (a != g_answers.end() && a->second.first == g_asked[id]) {
                *v = pname == GL_QUERY_RESULT_AVAILABLE ? 1 : static_cast<T>(a->second.second);
                return;
            }
        }
        if (pname == GL_QUERY_RESULT_AVAILABLE) *v = 0;
        else if (pname != GL_QUERY_RESULT_NO_WAIT) Synced<F>::Call(id, pname, v);
    }
};

void NoteBuffer(State& s, GLenum target, GLuint b) {
    if (target == GL_ARRAY_BUFFER) s.arrayBuffer = b;
    else if (target == GL_UNIFORM_BUFFER) s.genericUbo = b;
    else if (target == GL_SHADER_STORAGE_BUFFER) s.genericSsbo = b;
    else if (target == GL_PIXEL_UNPACK_BUFFER) s.pixelUnpackBuffer = b;
}
void NoteTexture(State& s, GLenum target, GLuint t) {
    State::Unit& u = s.units[s.activeUnit];
    if (target == GL_TEXTURE_2D) u.tex2D = t;
    else if (target == GL_TEXTURE_2D_ARRAY) u.tex2DArray = t;
    else if (target == GL_TEXTURE_3D) u.tex3D = t;
    else if (target == GL_TEXTURE_CUBE_MAP) u.texCube = t;
    else if (target == GL_TEXTURE_CUBE_MAP_ARRAY) u.texCubeArray = t;
}
void NotePacking(State& s, GLenum pname, GLint v) {
    if (pname == GL_UNPACK_ALIGNMENT) s.unpackAlignment = std::max(v, 1);
    else if (pname == GL_PACK_ALIGNMENT) s.packAlignment = std::max(v, 1);
    else if (pname == GL_UNPACK_ROW_LENGTH) s.unpackRowLength = std::max(v, 0);
}
void NoteRect(GLint* r, GLint x, GLint y, GLsizei w, GLsizei h) { r[0] = x, r[1] = y, r[2] = w, r[3] = h; }

// Names are given out on the calling thread (the worker never does), what they name made in its turn: a
// name made or let go every frame (ImGui's vertex array) would wait for all that is queued each time.
void APIENTRY MakeBuffer(GLuint name) { EnsureBuffer(name); }
void APIENTRY MakeVertexArray(GLuint name) { g->vaos[name] = std::make_unique<VertexArray>(); }
void APIENTRY Q_glGenBuffers(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) Queued<&MakeBuffer>::Call(out[i] = g->nextBuffer++);
}
void APIENTRY Q_glGenVertexArrays(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) Queued<&MakeVertexArray>::Call(out[i] = g->nextVao++);
}
void R_DeleteBuffers(const void* d, GLsizei n) { RunTimed<&X_glDeleteBuffers>(n, static_cast<const GLuint*>(d)); }
void APIENTRY Q_glDeleteBuffers(GLsizei n, const GLuint* names) {
    if (n <= 0 || !names) return;
    if (!PushWith<&R_DeleteBuffers>(names, sizeof(GLuint) * static_cast<size_t>(n), n)) return Synced<&X_glDeleteBuffers>::Call(n, names);
    for (GLsizei i = 0; i < n; ++i)
        for (GLuint* bound : {&g_made.arrayBuffer, &g_made.genericUbo, &g_made.genericSsbo, &g_made.pixelUnpackBuffer})
            if (*bound == names[i]) *bound = 0;
}
void R_DeleteVertexArrays(const void* d, GLsizei n) { RunTimed<&X_glDeleteVertexArrays>(n, static_cast<const GLuint*>(d)); }
void APIENTRY Q_glDeleteVertexArrays(GLsizei n, const GLuint* names) {
    if (n <= 0 || !names) return;
    if (!PushWith<&R_DeleteVertexArrays>(names, sizeof(GLuint) * static_cast<size_t>(n), n)) return Synced<&X_glDeleteVertexArrays>::Call(n, names);
    for (GLsizei i = 0; i < n; ++i)
        if (g_made.vao == names[i]) g_made.vao = 0;
}

struct QueuedEntry {
    const char* name;
    void*       call;
};
#define SE_Q(n) QueuedEntry{#n, reinterpret_cast<void*>(&Queued<&X_##n>::Call)}
#define SE_OWN(n, ...) QueuedEntry{#n, reinterpret_cast<void*>(&__VA_ARGS__)}
#define SE_UNIFORM(n, T, k) QueuedEntry{#n, reinterpret_cast<void*>(&QueuedUniform<&X_##n, T, k>::Call)}
#define SE_NOTE(n, ...) QueuedEntry{#n, reinterpret_cast<void*>(&Noted<&X_##n, __VA_ARGS__>::Call)}
const QueuedEntry kQueued[] = {
    SE_NOTE(glEnable, [](State& s, GLenum c) { SetCap(s, c, true); }),
    SE_NOTE(glDisable, [](State& s, GLenum c) { SetCap(s, c, false); }),
    SE_NOTE(glViewport, [](State& s, GLint x, GLint y, GLsizei w, GLsizei h) { NoteRect(s.viewport, x, y, w, h); }),
    SE_NOTE(glScissor, [](State& s, GLint x, GLint y, GLsizei w, GLsizei h) { NoteRect(s.scissor, x, y, w, h); }),
    SE_NOTE(glBlendFunc, [](State& s, GLenum a, GLenum b) { s.blendSrcRGB = s.blendSrcA = a, s.blendDstRGB = s.blendDstA = b; }),
    SE_NOTE(glBlendFuncSeparate, [](State& s, GLenum a, GLenum b, GLenum c, GLenum d) { s.blendSrcRGB = a, s.blendDstRGB = b, s.blendSrcA = c, s.blendDstA = d; }),
    SE_NOTE(glBlendEquation, [](State& s, GLenum e) { s.blendEqRGB = s.blendEqA = e; }),
    SE_NOTE(glBlendEquationSeparate, [](State& s, GLenum c, GLenum a) { s.blendEqRGB = c, s.blendEqA = a; }),
    SE_NOTE(glColorMask, [](State& s, GLboolean r, GLboolean gr, GLboolean b, GLboolean a) { s.colorMask[0] = r, s.colorMask[1] = gr, s.colorMask[2] = b, s.colorMask[3] = a; }),
    SE_NOTE(glDepthFunc, [](State& s, GLenum f) { s.depthFunc = f; }),
    SE_NOTE(glDepthMask, [](State& s, GLboolean on) { s.depthWrite = on; }),
    SE_NOTE(glCullFace, [](State& s, GLenum f) { s.cullFace = f; }),
    SE_NOTE(glFrontFace, [](State& s, GLenum f) { s.frontFace = f; }),
    SE_NOTE(glPolygonMode, [](State& s, GLenum, GLenum m) { s.polygonMode = m; }),
    SE_NOTE(glPolygonOffset, [](State& s, GLfloat f, GLfloat u) { s.polyFactor = f, s.polyUnits = u; }),
    SE_NOTE(glLineWidth, [](State& s, GLfloat w) { s.lineWidth = w; }),
    SE_NOTE(glClearColor, [](State& s, GLfloat r, GLfloat gr, GLfloat b, GLfloat a) { s.clearColor[0] = r, s.clearColor[1] = gr, s.clearColor[2] = b, s.clearColor[3] = a; }),
    SE_NOTE(glClearDepth, [](State& s, GLdouble d) { s.clearDepth = static_cast<float>(d); }),
    SE_NOTE(glClearDepthf, [](State& s, GLfloat d) { s.clearDepth = d; }),
    SE_NOTE(glActiveTexture, [](State& s, GLenum unit) { if (unit - GL_TEXTURE0 < static_cast<GLuint>(kMaxUnits)) s.activeUnit = unit - GL_TEXTURE0; }),
    SE_NOTE(glBindTexture, &NoteTexture),
    SE_NOTE(glBindSampler, [](State& s, GLuint unit, GLuint sampler) { if (unit < static_cast<GLuint>(kMaxUnits)) s.units[unit].sampler = sampler; }),
    SE_NOTE(glBindBuffer, &NoteBuffer),
    SE_NOTE(glBindBufferBase, [](State& s, GLenum target, GLuint i, GLuint b) { if (i < static_cast<GLuint>(kMaxBufferSlots)) NoteBuffer(s, target, b); }),
    SE_NOTE(glBindBufferRange, [](State& s, GLenum target, GLuint i, GLuint b, GLintptr, GLsizeiptr) { if (i < static_cast<GLuint>(kMaxBufferSlots)) NoteBuffer(s, target, b); }),
    SE_NOTE(glBindVertexArray, [](State& s, GLuint v) { s.vao = v; }),
    SE_NOTE(glUseProgram, [](State& s, GLuint p) { s.program = p; }),
    SE_NOTE(glBindRenderbuffer, [](State& s, GLenum, GLuint r) { s.renderbuffer = r; }),
    SE_NOTE(glBindFramebuffer, [](State& s, GLenum target, GLuint f) {
        if (target != GL_READ_FRAMEBUFFER) s.drawFb = f;
        if (target != GL_DRAW_FRAMEBUFFER) s.readFb = f;
    }),
    SE_NOTE(glPixelStorei, &NotePacking),
    SE_Q(glFlush), SE_Q(glClear), SE_Q(glDrawArrays), SE_Q(glDrawArraysInstanced), SE_Q(glDrawElements), SE_Q(glDrawElementsInstanced),
    SE_Q(glDrawElementsBaseVertex), SE_Q(glDrawElementsInstancedBaseVertex), SE_Q(glDispatchCompute), SE_Q(glDispatchComputeIndirect),
    SE_Q(glMemoryBarrier), SE_Q(glDrawArraysIndirect), SE_Q(glDrawElementsIndirect), 
    SE_NOTE(glTexStorage2D, [](State&, GLenum, GLsizei, GLenum, GLsizei, GLsizei) { g_facts.clear(); }),
    SE_NOTE(glTexStorage3D, [](State&, GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei) { g_facts.clear(); }),
    SE_OWN(glGetTexLevelParameteriv, Q_glGetTexLevelParameteriv),
    SE_Q(glTexParameteri), SE_Q(glTexParameterf), SE_Q(glGenerateMipmap), SE_Q(glCopyImageSubData), SE_Q(glBindImageTexture),
    SE_Q(glEnableVertexAttribArray), SE_Q(glDisableVertexAttribArray), SE_Q(glVertexAttribPointer), SE_Q(glVertexAttribIPointer),
    SE_Q(glVertexAttribDivisor), SE_Q(glFramebufferTexture2D), SE_Q(glFramebufferTexture), SE_Q(glFramebufferTextureLayer),
    SE_Q(glFramebufferRenderbuffer), SE_Q(glDrawBuffer), SE_Q(glReadBuffer), SE_Q(glBlitFramebuffer), SE_Q(glRenderbufferStorage),
    SE_Q(glUniform1i), SE_Q(glUniform2i), SE_Q(glUniform3i), SE_Q(glUniform4i), SE_Q(glUniform1ui),
    SE_Q(glUniform1f), SE_Q(glUniform2f), SE_Q(glUniform3f), SE_Q(glUniform4f),
    SE_UNIFORM(glUniform1iv, GLint, 1), SE_UNIFORM(glUniform2iv, GLint, 2), SE_UNIFORM(glUniform3iv, GLint, 3), SE_UNIFORM(glUniform4iv, GLint, 4),
    SE_UNIFORM(glUniform1fv, GLfloat, 1), SE_UNIFORM(glUniform2fv, GLfloat, 2), SE_UNIFORM(glUniform3fv, GLfloat, 3), SE_UNIFORM(glUniform4fv, GLfloat, 4),
    SE_OWN(glUniformMatrix3fv, QueuedMatrix<&X_glUniformMatrix3fv, 9>::Call), SE_OWN(glUniformMatrix4fv, QueuedMatrix<&X_glUniformMatrix4fv, 16>::Call),
    SE_OWN(glGenBuffers, Q_glGenBuffers), SE_OWN(glDeleteBuffers, Q_glDeleteBuffers), SE_OWN(glGenVertexArrays, Q_glGenVertexArrays), SE_OWN(glDeleteVertexArrays, Q_glDeleteVertexArrays),
    SE_OWN(glBufferData, Q_glBufferData), SE_OWN(glBufferSubData, Q_glBufferSubData), SE_OWN(glDrawBuffers, Q_glDrawBuffers),
    SE_OWN(glClearBufferfv, Q_glClearBufferfv), SE_OWN(glTexImage2D, Q_glTexImage2D), SE_OWN(glTexImage3D, Q_glTexImage3D),
    SE_OWN(glTexSubImage2D, Q_glTexSubImage2D), SE_OWN(glCompressedTexSubImage2D, Q_glCompressedTexSubImage2D),
    SE_OWN(glGetIntegerv, Q_glGetIntegerv), SE_OWN(glGetFloatv, Q_glGetFloatv), SE_OWN(glGetBooleanv, Q_glGetBooleanv), SE_OWN(glIsEnabled, Q_glIsEnabled),
    SE_OWN(glGetError, X_glGetError), SE_OWN(glPushDebugGroup, X_glPushDebugGroup), SE_OWN(glPopDebugGroup, X_glPopDebugGroup),
    SE_OWN(glGetUniformLocation, Q_glGetUniformLocation), SE_OWN(glLinkProgram, Q_glLinkProgram), SE_OWN(glDeleteProgram, Q_glDeleteProgram),
    SE_OWN(glGenQueries, Q_glGenQueries), SE_OWN(glQueryCounter, Q_glQueryCounter), SE_OWN(glBeginQuery, Q_glBeginQuery), SE_OWN(glEndQuery, Q_glEndQuery), SE_OWN(glDeleteQueries, Q_glDeleteQueries),
    SE_OWN(glGetQueryObjectiv, QueuedAnswer<&X_glGetQueryObjectiv, GLint>::Call), SE_OWN(glGetQueryObjectuiv, QueuedAnswer<&X_glGetQueryObjectuiv, GLuint>::Call),
    SE_OWN(glGetQueryObjecti64v, QueuedAnswer<&X_glGetQueryObjecti64v, GLint64>::Call), SE_OWN(glGetQueryObjectui64v, QueuedAnswer<&X_glGetQueryObjectui64v, GLuint64>::Call),
};
#undef SE_Q
#undef SE_OWN
#undef SE_UNIFORM
#undef SE_NOTE
