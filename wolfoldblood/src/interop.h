// Included by core.cpp. OpenGL <-> Direct3D 11 sharing through WGL_NV_DX_interop2. DLSS (NGX) runs
// on a private D3D11 device; GL textures of the game are copied into shared textures and back.
// Everything here runs on the render thread with the game's GL context current.
#pragma once

namespace interop {
using Microsoft::WRL::ComPtr;

#define WOB_GL_FUNCTIONS(X) \
	X(HANDLE, wglDXOpenDeviceNV, void *) \
	X(BOOL, wglDXCloseDeviceNV, HANDLE) \
	X(HANDLE, wglDXRegisterObjectNV, HANDLE, void *, GLuint, GLenum, GLenum) \
	X(BOOL, wglDXUnregisterObjectNV, HANDLE, HANDLE) \
	X(BOOL, wglDXLockObjectsNV, HANDLE, GLint, HANDLE *) \
	X(BOOL, wglDXUnlockObjectsNV, HANDLE, GLint, HANDLE *) \
	X(void, glGenFramebuffers, GLsizei, GLuint *) \
	X(void, glBindBuffer, GLenum, GLuint) \
	X(void, glClearBufferfv, GLenum, GLint, const GLfloat *) \
	X(void, glGenerateTextureMipmap, GLuint) \
	X(void, glProgramUniform4fv, GLuint, GLint, GLsizei, const GLfloat *) \
	X(void, glCreateBuffers, GLsizei, GLuint *) \
	X(void, glNamedBufferData, GLuint, ptrdiff_t, const void *, GLenum) \
	X(void, glCreateVertexArrays, GLsizei, GLuint *) \
	X(void, glVertexArrayVertexBuffer, GLuint, GLuint, GLuint, ptrdiff_t, GLsizei) \
	X(void, glEnableVertexArrayAttrib, GLuint, GLuint) \
	X(void, glVertexArrayAttribFormat, GLuint, GLuint, GLint, GLenum, GLboolean, GLuint) \
	X(void, glVertexArrayAttribBinding, GLuint, GLuint, GLuint) \
	X(GLint, glGetAttribLocation, GLuint, const char *) \
	X(void, glCreateTextures, GLenum, GLsizei, GLuint *) \
	X(void, glTextureStorage2D, GLuint, GLsizei, GLenum, GLsizei, GLsizei) \
	X(void, glCreateFramebuffers, GLsizei, GLuint *) \
	X(void, glNamedFramebufferTexture, GLuint, GLenum, GLuint, GLint) \
	X(void, glBlitNamedFramebuffer, GLuint, GLuint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) \
	X(void, glGetUniformfv, GLuint, GLint, GLfloat *) \
	X(void, glGetTextureImage, GLuint, GLint, GLenum, GLenum, GLsizei, void *) \
	X(void, glGetTextureSubImage, GLuint, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, GLsizei, void *) \
	X(void, glDeleteFramebuffers, GLsizei, const GLuint *) \
	X(void, glBindFramebuffer, GLenum, GLuint) \
	X(void, glFramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint) \
	X(void, glBlitFramebuffer, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) \
	X(GLenum, glCheckFramebufferStatus, GLenum) \
	X(GLint, glGetUniformLocation, GLuint, const char *) \
	X(void, glGetUniformiv, GLuint, GLint, GLint *) \
	X(void, glActiveTexture, GLenum) \
	X(void, glGetTextureLevelParameteriv, GLuint, GLint, GLenum, GLint *) \
	X(GLuint, glCreateShader, GLenum) \
	X(void, glShaderSource, GLuint, GLsizei, const char *const *, const GLint *) \
	X(void, glCompileShader, GLuint) \
	X(void, glGetShaderiv, GLuint, GLenum, GLint *) \
	X(void, glGetShaderInfoLog, GLuint, GLsizei, GLsizei *, char *) \
	X(GLuint, glCreateProgram, void) \
	X(void, glAttachShader, GLuint, GLuint) \
	X(void, glLinkProgram, GLuint) \
	X(void, glGetProgramiv, GLuint, GLenum, GLint *) \
	X(void, glGetProgramInfoLog, GLuint, GLsizei, GLsizei *, char *) \
	X(void, glDeleteShader, GLuint) \
	X(void, glUseProgram, GLuint) \
	X(void, glUniform1i, GLint, GLint) \
	X(void, glUniform2f, GLint, GLfloat, GLfloat) \
	X(void, glUniform1f, GLint, GLfloat) \
	X(void, glUniform4fv, GLint, GLsizei, const GLfloat *) \
	X(void, glGenVertexArrays, GLsizei, GLuint *) \
	X(void, glBindVertexArray, GLuint) \
	X(void, glGenSamplers, GLsizei, GLuint *) \
	X(void, glBindSampler, GLuint, GLuint) \
	X(void, glSamplerParameteri, GLuint, GLenum, GLint) \
	X(void, glDrawBuffers, GLsizei, const GLenum *) \
	X(void, glCopyImageSubData, GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei) \
	X(void, glViewportIndexedf, GLuint, GLfloat, GLfloat, GLfloat, GLfloat) \
	X(void, glGetFloati_v, GLenum, GLuint, GLfloat *) \
	X(void, glTextureView, GLuint, GLenum, GLuint, GLenum, GLuint, GLuint, GLuint, GLuint) \
	X(void, glTextureParameteri, GLuint, GLenum, GLint) \
	X(void, glTexStorage2D, GLenum, GLsizei, GLenum, GLsizei, GLsizei) \
	X(void, glBindAttribLocation, GLuint, GLuint, const char *) \
	X(GLuint, glGetUniformBlockIndex, GLuint, const char *) \
	X(void, glGetActiveUniformBlockiv, GLuint, GLuint, GLenum, GLint *) \
	X(void, glGetNamedBufferParameteriv, GLuint, GLenum, GLint *) \
	X(void, glUniformBlockBinding, GLuint, GLuint, GLuint) \
	X(void, glBindBufferRange, GLenum, GLuint, GLuint, ptrdiff_t, ptrdiff_t) \
	X(void, glBindBufferBase, GLenum, GLuint, GLuint) \
	X(void, glCopyNamedBufferSubData, GLuint, GLuint, ptrdiff_t, ptrdiff_t, ptrdiff_t) \
	X(void, glGetIntegeri_v, GLenum, GLuint, GLint *) \
	X(void, glGetInteger64i_v, GLenum, GLuint, long long *) \
	X(void, glDrawElementsBaseVertex, GLenum, GLsizei, GLenum, const void *, GLint) \
	X(void, glDeleteProgram, GLuint) \
	X(void, glDeleteBuffers, GLsizei, const GLuint *)

#define X(ret, name, ...) inline ret (WINAPI *name)(__VA_ARGS__) = nullptr;
WOB_GL_FUNCTIONS(X)
#undef X

constexpr GLenum GL_READ_FRAMEBUFFER_ = 0x8CA8, GL_DRAW_FRAMEBUFFER_ = 0x8CA9, GL_READ_FRAMEBUFFER_BINDING_ = 0x8CAA;
constexpr GLenum GL_FRAMEBUFFER_ = 0x8D40, GL_DRAW_FRAMEBUFFER_BINDING_ = 0x8CA6, GL_COLOR_ATTACHMENT0_ = 0x8CE0,
	GL_FRAMEBUFFER_COMPLETE_ = 0x8CD5;
using GLchar_ = char;
constexpr GLenum GL_FRAGMENT_SHADER_ = 0x8B30, GL_VERTEX_SHADER_ = 0x8B31, GL_COMPILE_STATUS_ = 0x8B81, GL_LINK_STATUS_ = 0x8B82,
	GL_CURRENT_PROGRAM_ = 0x8B8D, GL_VERTEX_ARRAY_BINDING_ = 0x85B5, GL_SAMPLER_BINDING_ = 0x8919, GL_VIEWPORT_ = 0x0BA2,
	GL_COLOR_ATTACHMENT1_ = 0x8CE1, GL_TEXTURE_MIN_FILTER_ = 0x2801, GL_TEXTURE_MAG_FILTER_ = 0x2800, GL_NEAREST_ = 0x2600,
	GL_TEXTURE_WRAP_S_ = 0x2802, GL_TEXTURE_WRAP_T_ = 0x2803, GL_CLAMP_TO_EDGE_ = 0x812F, GL_TRIANGLES_ = 0x0004,
	GL_R32F_ = 0x822E, GL_RG16F_ = 0x822F, GL_RGBA8_ = 0x8058, GL_FRAMEBUFFER_SRGB_ = 0x8DB9, GL_DEPTH_STENCIL_TEXTURE_MODE_ = 0x90EA,
	GL_STENCIL_TEST_ = 0x0B90, GL_BLEND_ = 0x0BE2, GL_CULL_FACE_ = 0x0B44, GL_DEPTH_TEST_ = 0x0B71, GL_SCISSOR_TEST_ = 0x0C11;
constexpr GLenum GL_DEPTH24_STENCIL8_ = 0x88F0, GL_STENCIL_INDEX_ = 0x1901;
constexpr GLenum GL_ACTIVE_TEXTURE_ = 0x84E0, GL_TEXTURE0_ = 0x84C0;
constexpr GLenum WGL_ACCESS_READ_WRITE_NV_ = 0x0001;

inline bool load_functions(void (*log)(const char *, ...))
{
	bool ok = true;
#define X(ret, name, ...) \
	name = reinterpret_cast<decltype(name)>(wglGetProcAddress(#name)); \
	if (!name) { log("interop: missing %s", #name); ok = false; }
	WOB_GL_FUNCTIONS(X)
#undef X
	return ok;
}

// Fills a shared RGBA8 texture from GL and reads one pixel back in D3D11. Returns true when the
// colour made the whole trip. Restores the GL state it touches.
inline bool self_test(void (*log)(const char *, ...))
{
	if (!wglGetCurrentContext()) { log("interop test: no current GL context"); return false; }
	if (!load_functions(log)) return false;
	ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
	const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context)))
	{ log("interop test: D3D11CreateDevice failed"); return false; }
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1; desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1; desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	ComPtr<ID3D11Texture2D> shared, staging;
	if (FAILED(device->CreateTexture2D(&desc, nullptr, &shared))) { log("interop test: CreateTexture2D failed"); return false; }
	desc.BindFlags = 0; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) { log("interop test: staging failed"); return false; }

	HANDLE gl_device = wglDXOpenDeviceNV(device.Get());
	if (!gl_device) { log("interop test: wglDXOpenDeviceNV failed (error %lu)", GetLastError()); return false; }
	GLint old_texture = 0, old_fbo = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_, &old_fbo);
	GLuint texture = 0, fbo = 0;
	glGenTextures(1, &texture);
	HANDLE object = wglDXRegisterObjectNV(gl_device, shared.Get(), texture, GL_TEXTURE_2D, WGL_ACCESS_READ_WRITE_NV_);
	bool ok = false;
	if (!object) log("interop test: wglDXRegisterObjectNV failed (error %lu)", GetLastError());
	else if (!wglDXLockObjectsNV(gl_device, 1, &object)) log("interop test: lock failed (error %lu)", GetLastError());
	else
	{
		glGenFramebuffers(1, &fbo);
		glBindFramebuffer(GL_FRAMEBUFFER_, fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D, texture, 0);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER_) != GL_FRAMEBUFFER_COMPLETE_) log("interop test: framebuffer incomplete");
		else
		{
			GLfloat clear[4]; glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
			GLboolean mask[4]; glGetBooleanv(GL_COLOR_WRITEMASK, mask);
			GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST); glDisable(GL_SCISSOR_TEST);
			glColorMask(1, 1, 1, 1);
			glClearColor(1.0f, 0.5f, 0.25f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			glClearColor(clear[0], clear[1], clear[2], clear[3]);
			glColorMask(mask[0], mask[1], mask[2], mask[3]);
			if (scissor) glEnable(GL_SCISSOR_TEST);
			glFinish();
			ok = true;
		}
		glBindFramebuffer(GL_FRAMEBUFFER_, old_fbo);
		wglDXUnlockObjectsNV(gl_device, 1, &object);
	}
	bool match = false;
	if (ok)
	{
		context->CopyResource(staging.Get(), shared.Get());
		D3D11_MAPPED_SUBRESOURCE map;
		if (SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
		{
			const uint8_t *p = static_cast<const uint8_t *>(map.pData);
			log("interop test: D3D11 reads %u %u %u %u (expected 255 128 64 255)", p[0], p[1], p[2], p[3]);
			match = p[0] == 255 && abs(int(p[1]) - 128) <= 1 && abs(int(p[2]) - 64) <= 1 && p[3] == 255;
			context->Unmap(staging.Get(), 0);
		}
	}
	if (fbo) glDeleteFramebuffers(1, &fbo);
	if (object) wglDXUnregisterObjectNV(gl_device, object);
	glDeleteTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, old_texture);
	wglDXCloseDeviceNV(gl_device);
	log("interop test: %s", match ? "PASS" : "FAIL");
	return match;
}
}
