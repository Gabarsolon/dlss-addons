// Lens flares (lanterns, lamps) flickered with Super Resolution. The engine shows a flare as strongly as
// the number of samples of a small quad at the light that pass the depth test (vertex shader 8fcaad94,
// inside an occlusion query, read two to three frames later). At a reduced resolution that quad is a few
// pixels, and the sub-pixel jitter moves whole rows of it in and out of sight: a lantern's count went
// 10, 1, 10, 2 and its glow with it.
//
// The engine gets the average of the last frames instead. When it draws the quad, its query is filled
// with that many samples and ended, and a query of ours takes the quad itself to keep measuring.
#pragma once
namespace flares
{
constexpr uint32_t kVertexShader = 0x8fcaad94;
constexpr GLenum kSamplesPassed = 0x8914;
constexpr int kHistory = 9;           // frames averaged: covers a round of the jitter's two axes (2 x 4 and 9)
constexpr float kSameLight = 12.0f;   // world units a light may move between two frames
inline bool enabled = true;
inline float constants[16];           // the quad's object to clip matrix, by rows

struct Pending { GLuint id; bool ours; };
struct Flare { float at[3]; unsigned count[kHistory]; int seen = 0, next = 0; long shown = -1; uint64_t frame = 0; std::vector<Pending> pending; };
inline std::vector<Flare> list;
inline std::vector<GLuint> spare;     // finished queries of ours, for reuse
inline GLuint program = 0, vao = 0;
inline bool failed = false;
inline void (APIENTRY *gen)(GLsizei, GLuint *), (APIENTRY *begin)(GLenum, GLuint), (APIENTRY *end)(GLenum);
inline void (APIENTRY *current)(GLenum, GLenum, GLint *), (APIENTRY *result)(GLuint, GLenum, GLuint *);

inline bool load(void (*log)(const char *, ...))
{
	if (program || failed) return program != 0;
	failed = true;
	gen = reinterpret_cast<decltype(gen)>(wglGetProcAddress("glGenQueries"));
	begin = reinterpret_cast<decltype(begin)>(wglGetProcAddress("glBeginQuery"));
	end = reinterpret_cast<decltype(end)>(wglGetProcAddress("glEndQuery"));
	current = reinterpret_cast<decltype(current)>(wglGetProcAddress("glGetQueryiv"));
	result = reinterpret_cast<decltype(result)>(wglGetProcAddress("glGetQueryObjectuiv"));
	if (!gen || !begin || !end || !current || !result) { log("flares: query functions missing"); return false; }
	const char *source[2] = {
		"#version 430 core\nvoid main() { gl_Position = vec4(vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * 2.0 - 1.0, 0.0, 1.0); }",
		"#version 430 core\nvoid main() {}" };
	const GLuint made = interop::glCreateProgram();
	for (int i = 0; i < 2; ++i)
	{
		const GLuint shader = interop::glCreateShader(i ? 0x8B30 /* FRAGMENT */ : 0x8B31 /* VERTEX */);
		interop::glShaderSource(shader, 1, &source[i], nullptr); interop::glCompileShader(shader);
		interop::glAttachShader(made, shader); interop::glDeleteShader(shader);
	}
	interop::glLinkProgram(made);
	GLint linked = 0; interop::glGetProgramiv(made, 0x8B82 /* LINK_STATUS */, &linked);
	if (!linked) { log("flares: program failed"); return false; }
	interop::glCreateVertexArrays(1, &vao);
	program = made; failed = false;
	log("flares: steadying lens flare visibility");
	return true;
}

// Draws exactly this many samples into the query that is open.
inline void fill(unsigned samples, unsigned w)
{
	GLint old_program = 0, old_vao = 0, box[4];
	glGetIntegerv(interop::GL_CURRENT_PROGRAM_, &old_program); glGetIntegerv(interop::GL_VERTEX_ARRAY_BINDING_, &old_vao);
	glGetIntegerv(GL_SCISSOR_BOX, box);
	const GLenum off[] = { GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE };
	GLboolean was[3]; for (int i = 0; i < 3; ++i) { was[i] = glIsEnabled(off[i]); if (was[i]) glDisable(off[i]); }
	const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST); if (!scissor) glEnable(GL_SCISSOR_TEST);
	interop::glUseProgram(program); interop::glBindVertexArray(vao);
	// Whole rows, then the rest of one, away from the border the jitter moves.
	const unsigned width = w - 8, rows = samples / width, rest = samples % width;
	if (rows) { glScissor(4, 4, GLsizei(width), GLsizei(rows)); glDrawArrays(GL_TRIANGLES, 0, 3); }
	if (rest) { glScissor(4, GLint(4 + rows), GLsizei(rest), 1); glDrawArrays(GL_TRIANGLES, 0, 3); }
	interop::glBindVertexArray(GLuint(old_vao)); interop::glUseProgram(GLuint(old_program));
	glScissor(box[0], box[1], box[2], box[3]);
	if (!scissor) glDisable(GL_SCISSOR_TEST);
	for (int i = 0; i < 3; ++i) if (was[i]) glEnable(off[i]);
}

// The light's place in the world: the quad's origin on screen, through the camera's matrix (rows).
inline bool place(const float vp[16], float at[3])
{
	const int row[3] = { 0, 1, 3 };
	double m[3][4];
	for (int r = 0; r < 3; ++r) { for (int c = 0; c < 3; ++c) m[r][c] = vp[row[r] * 4 + c]; m[r][3] = double(constants[row[r] * 4 + 3]) - vp[row[r] * 4 + 3]; }
	for (int c = 0; c < 3; ++c)
	{
		int p = c; for (int r = c + 1; r < 3; ++r) if (std::abs(m[r][c]) > std::abs(m[p][c])) p = r;
		if (std::abs(m[p][c]) < 1e-9) return false;
		std::swap(m[c], m[p]);
		for (int r = 0; r < 3; ++r) if (r != c) { const double f = m[r][c] / m[c][c]; for (int k = c; k < 4; ++k) m[r][k] -= f * m[c][k]; }
	}
	for (int c = 0; c < 3; ++c) { at[c] = float(m[c][3] / m[c][c]); if (!std::isfinite(at[c])) return false; }
	return true;
}

// Before the engine draws a flare's quad. in_replay keeps ReShade's reports of our draws out of the add-on.
inline void draw(uint64_t frame, const float vp[16], unsigned w, unsigned h, bool &in_replay, void (*log)(const char *, ...))
{
	if (!enabled || w < 64 || h < 64 || !load(log)) return;
	GLint theirs = 0, samples = 0; current(kSamplesPassed, 0x8865 /* CURRENT_QUERY */, &theirs);
	glGetIntegerv(0x80A9 /* SAMPLES */, &samples);
	float at[3];
	if (!theirs || samples > 1 || !place(vp, at)) return;
	Flare *flare = nullptr; float best = kSameLight * kSameLight;
	for (auto &f : list)
	{
		for (const auto &p : f.pending) if (p.ours && p.id == GLuint(theirs)) return; // a second draw in one query
		if (f.frame == frame) continue;
		const float x = f.at[0] - at[0], y = f.at[1] - at[1], z = f.at[2] - at[2], d = x * x + y * y + z * z;
		if (d < best) { best = d; flare = &f; }
	}
	if (!flare) { if (list.size() >= 512) return; list.emplace_back(); flare = &list.back(); }
	memcpy(flare->at, at, sizeof at); flare->frame = frame;
	if (flare->pending.size() >= 6) return;
	if (!flare->seen) { flare->pending.push_back({ GLuint(theirs), false }); return; } // nothing known yet: the engine's own count
	double mean = 0; for (int i = 0; i < flare->seen; ++i) mean += flare->count[i];
	mean /= flare->seen;
	// Stay on a whole number until the average has clearly left it.
	if (flare->shown < 0 || std::abs(mean - double(flare->shown)) > 0.75 || mean == 0) flare->shown = std::lround(mean);
	if (flare->shown > 0) { in_replay = true; fill((std::min)(unsigned(flare->shown), (w - 8) * (h - 8)), w); in_replay = false; }
	GLuint ours = 0;
	if (spare.empty()) gen(1, &ours); else { ours = spare.back(); spare.pop_back(); }
	end(kSamplesPassed); begin(kSamplesPassed, ours); // the engine's own glEndQuery closes this one
	flare->pending.push_back({ ours, true });
}

// Once a frame: collect finished counts without waiting, forget lights that are gone.
inline void present(uint64_t frame)
{
	for (size_t n = 0; n < list.size();)
	{
		Flare &f = list[n];
		while (!f.pending.empty())
		{
			const Pending p = f.pending.front();
			GLuint ready = 0, value = 0; result(p.id, 0x8867 /* QUERY_RESULT_AVAILABLE */, &ready);
			if (!ready) break;
			result(p.id, 0x8866 /* QUERY_RESULT */, &value);
			f.count[f.next] = value; f.next = (f.next + 1) % kHistory; f.seen = (std::min)(f.seen + 1, kHistory);
			if (p.ours) spare.push_back(p.id);
			f.pending.erase(f.pending.begin());
		}
		if (f.pending.empty() && f.frame + 30 < frame) { std::swap(f, list.back()); list.pop_back(); } else ++n;
	}
}
}
