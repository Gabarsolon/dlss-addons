// Included by core.cpp, development builds only. Records how scene draws are fed: for a few frames
// in a row, every draw before the grade with its program, geometry, uniform arrays and uniform
// buffers. Used to work out how the game sends object and bone transforms.
#pragma once

namespace probe {
typedef void (APIENTRY *PGetIntegeri_v)(GLenum, GLuint, GLint *);
typedef void (APIENTRY *PGetInteger64i_v)(GLenum, GLuint, long long *);
typedef void (APIENTRY *PGetActiveUniform)(GLuint, GLuint, GLsizei, GLsizei *, GLint *, GLenum *, char *);
typedef void (APIENTRY *PGetVertexAttribiv)(GLuint, GLenum, GLint *);
typedef void (APIENTRY *PGetVertexAttribPointerv)(GLuint, GLenum, void **);
typedef void (APIENTRY *PGetActiveUniformBlockiv)(GLuint, GLuint, GLenum, GLint *);
typedef void (APIENTRY *PGetActiveUniformBlockName)(GLuint, GLuint, GLsizei, GLsizei *, char *);
typedef void (APIENTRY *PGetNamedBufferSubData)(GLuint, ptrdiff_t, ptrdiff_t, void *);
typedef void (APIENTRY *PGetActiveAttrib)(GLuint, GLuint, GLsizei, GLsizei *, GLint *, GLenum *, char *);
PGetIntegeri_v GetIntegeri_v; PGetInteger64i_v GetInteger64i_v; PGetActiveUniform GetActiveUniform; PGetVertexAttribiv GetVertexAttribiv;
PGetVertexAttribPointerv GetVertexAttribPointerv; PGetActiveUniformBlockiv GetActiveUniformBlockiv; PGetActiveUniformBlockName GetActiveUniformBlockName;
PGetNamedBufferSubData GetNamedBufferSubData; PGetActiveAttrib GetActiveAttrib;

bool load()
{
	auto get = [](auto &f, const char *name) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(wglGetProcAddress(name)); return f != nullptr; };
	return get(GetIntegeri_v, "glGetIntegeri_v") && get(GetInteger64i_v, "glGetInteger64i_v") && get(GetActiveUniform, "glGetActiveUniform") && get(GetVertexAttribiv, "glGetVertexAttribiv") &&
		get(GetVertexAttribPointerv, "glGetVertexAttribPointerv") && get(GetActiveUniformBlockiv, "glGetActiveUniformBlockiv") &&
		get(GetActiveUniformBlockName, "glGetActiveUniformBlockName") && get(GetNamedBufferSubData, "glGetNamedBufferSubData") && get(GetActiveAttrib, "glGetActiveAttrib");
}

FILE *file = nullptr;
std::unordered_set<GLuint> described;

uint32_t fnv(const void *data, size_t size) { uint32_t h = 2166136261u; for (size_t i = 0; i < size; ++i) h = (h ^ static_cast<const uint8_t *>(data)[i]) * 16777619u; return h; }

void describe(GLuint program, uint32_t vs, uint32_t fs)
{
	if (!described.insert(program).second) return;
	fprintf(file, "PROGRAM %u vs=%08x fs=%08x\n", program, vs, fs);
	char name[256]; GLint size = 0, count = 0; GLenum type = 0;
	interop::glGetProgramiv(program, 0x8B86 /* ACTIVE_UNIFORMS */, &count);
	for (GLint i = 0; i < count; ++i) { GetActiveUniform(program, i, sizeof name, nullptr, &size, &type, name); fprintf(file, " uniform %s[%d] type=%x loc=%d\n", name, size, type, interop::glGetUniformLocation(program, name)); }
	count = 0; interop::glGetProgramiv(program, 0x8A36 /* ACTIVE_UNIFORM_BLOCKS */, &count);
	for (GLint i = 0; i < count; ++i)
	{
		GLint bytes = 0, binding = 0; GetActiveUniformBlockiv(program, i, 0x8A40, &bytes); GetActiveUniformBlockiv(program, i, 0x8A3F, &binding);
		GetActiveUniformBlockName(program, i, sizeof name, nullptr, name); fprintf(file, " block %s bytes=%d binding=%d\n", name, bytes, binding);
	}
	count = 0; interop::glGetProgramiv(program, 0x8B89 /* ACTIVE_ATTRIBUTES */, &count);
	for (GLint i = 0; i < count; ++i) { GetActiveAttrib(program, i, sizeof name, nullptr, &size, &type, name); fprintf(file, " attrib %s type=%x loc=%d\n", name, type, interop::glGetAttribLocation(program, name)); }
}

// One scene draw. Reads GL state only.
void draw(uint64_t frame, unsigned index, uint32_t vs, uint32_t fs, bool indexed, uint32_t count, uint32_t first, int32_t base, uint32_t w, uint32_t h, bool color)
{
	GLint program = 0, vao = 0, ibo = 0; glGetIntegerv(0x8B8D, &program); glGetIntegerv(0x85B5, &vao); glGetIntegerv(0x8895, &ibo);
	if (!program) return;
	describe(program, vs, fs);
	fprintf(file, "D f=%llu i=%u p=%d vs=%08x fs=%08x %s n=%u first=%u base=%d rt=%ux%u c=%d vao=%d ibo=%d isize=%u\n", (unsigned long long)frame, index, program, vs, fs, indexed ? "idx" : "arr", count, first, base, w, h, color ? 1 : 0, vao, ibo, 0u);
	const GLint va = interop::glGetUniformLocation(program, "_va_[0]");
	if (va >= 0)
	{
		GLint uniforms = 0, size = 0; GLenum type = 0; char name[256];
		interop::glGetProgramiv(program, 0x8B86, &uniforms);
		for (GLint i = 0; i < uniforms; ++i) { GetActiveUniform(program, i, sizeof name, nullptr, &size, &type, name); if (!strncmp(name, "_va_", 4)) break; size = 0; }
		fprintf(file, " va");
		for (GLint i = 0; i < size && i < 64; ++i)
		{
			snprintf(name, sizeof name, "_va_[%d]", i);
			const GLint l = interop::glGetUniformLocation(program, name); GLfloat v[4] = {};
			if (l >= 0) interop::glGetUniformfv(program, l, v);
			fprintf(file, " %.9g,%.9g,%.9g,%.9g", v[0], v[1], v[2], v[3]);
		}
		fputc('\n', file);
	}
	GLint blocks = 0; interop::glGetProgramiv(program, 0x8A36, &blocks);
	for (GLint i = 0; i < blocks; ++i)
	{
		GLint binding = 0, buffer = 0, bytes = 0; long long offset = 0, size = 0;
		GetActiveUniformBlockiv(program, i, 0x8A3F, &binding); GetActiveUniformBlockiv(program, i, 0x8A40, &bytes);
		GetIntegeri_v(0x8A28, binding, &buffer); GetInteger64i_v(0x8A29, binding, &offset); GetInteger64i_v(0x8A2A, binding, &size);
		std::vector<float> data(size_t((std::min)(bytes, 65536)) / 4);
		if (buffer) { while (glGetError()) {} GetNamedBufferSubData(buffer, ptrdiff_t(offset), ptrdiff_t(size ? (std::min)((long long)data.size() * 4, size) : (long long)data.size() * 4), data.data()); }
		fprintf(file, " ubo %d bind=%d buf=%d off=%lld size=%lld err=%x hash=%08x:", i, binding, buffer, offset, size, glGetError(), fnv(data.data(), data.size() * 4));
		for (size_t k = 0; k < 36 && k < data.size(); ++k) fprintf(file, " %.6g", data[k]);
		fputc('\n', file);
	}
	for (GLuint a = 0; a < 16; ++a)
	{
		GLint on = 0; GetVertexAttribiv(a, 0x8622, &on); if (!on) continue;
		GLint buffer = 0, size = 0, type = 0, stride = 0, integer = 0; void *pointer = nullptr;
		GetVertexAttribiv(a, 0x889F, &buffer); GetVertexAttribiv(a, 0x8623, &size); GetVertexAttribiv(a, 0x8625, &type); GetVertexAttribiv(a, 0x8624, &stride); GetVertexAttribiv(a, 0x88FD, &integer);
		GetVertexAttribPointerv(a, 0x8645, &pointer);
		fprintf(file, " at%u b=%d s=%d t=%x st=%d i=%d o=%llu", a, buffer, size, type, stride, integer, (unsigned long long)pointer);
	}
	fputc('\n', file);
}
}
