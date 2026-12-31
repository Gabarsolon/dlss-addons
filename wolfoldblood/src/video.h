// NVIDIA RTX Video Super Resolution for the pre-rendered videos (Bink, 1920x1080, shown full screen).
//
// The game draws a video with one quad and a fragment shader (74af5057) that turns three planes, Y, Cr
// and Cb, into colour. Before that draw the planes are converted to RGB at the video's own size, VSR
// enlarges the result to the screen, and it is written back as three full-size planes that take the
// place of the game's textures for the draw. The game's own draw, with its position, gamma and the text
// after it, is untouched.
//
// Built only when RTX_VIDEO_SDK points at the RTX Video SDK 1.1 (WOB_VIDEO_SDK); nvngx_vsr.dll next to
// the game is the runtime.
#pragma once
#include <nvsdk_ngx_helpers_vsr.h>
namespace video
{
constexpr UINT kWidth = 1920, kHeight = 1080, kPlaneHeight = 1088; // Bink rounds the planes up; the shader skips the rest
constexpr const char *kPlanes[3] = { "samp_binky", "samp_binkcr", "samp_binkcb" };
inline bool enabled = true;
inline int quality = 2; // 1 Low, 2 Medium, 3 High, 4 Ultra
// Development: called once with the frame before and after, then cleared.
inline void (*dump)(GLuint input, GLuint output, UINT w, UINT h) = nullptr;
inline const char *status = "no video played yet";

constexpr char kVertex[] = "#version 430 core\nvoid main() { gl_Position = vec4(vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * 2.0 - 1.0, 0.0, 1.0); }";
// The game's own conversion without its gamma, which the game's draw applies afterwards.
constexpr char kToRgb[] = R"(#version 430 core
uniform sampler2D uY, uCr, uCb;
out vec4 color;
void main() {
	vec2 uv = gl_FragCoord.xy / vec2(1920.0, 1088.0);
	float y = texture(uY, uv).x, cr = texture(uCr, uv).x, cb = texture(uCb, uv).x;
	color = vec4(clamp(vec3(y) + vec3(1.402, -0.71414, 0.0) * cr + vec3(0.0, -0.34414, 1.772) * cb + vec3(-0.70374902, 0.53121506, -0.88947451), 0.0, 1.0), 1.0);
}
)";
constexpr char kToPlanes[] = R"(#version 430 core
uniform sampler2D uY;
layout(location = 0) out vec4 y; layout(location = 1) out vec4 cr; layout(location = 2) out vec4 cb;
void main() {
	ivec2 p = min(ivec2(gl_FragCoord.xy), textureSize(uY, 0) - 1);
	vec3 c = texelFetch(uY, p, 0).rgb;
	float l = dot(c, vec3(0.299, 0.587, 0.114));
	y = vec4(l); cr = vec4((c.r - l) / 1.402 + 0.70374902 / 1.402); cb = vec4((c.b - l) / 1.772 + 0.88947451 / 1.772);
}
)";

struct Enhancer
{
	dlss::Shared input, output;
	NVSDK_NGX_Parameter *parameters = nullptr;
	NVSDK_NGX_Handle *feature = nullptr;
	GLuint to_rgb = 0, to_planes = 0, fbo = 0, sampler = 0, planes[3] = {};
	UINT width = 0, height = 0;
	bool started = false, failed = false, evaluated = false;

	GLuint link(dlss::Engine &engine, const char *fragment)
	{
		const GLuint vs = engine.compile(interop::GL_VERTEX_SHADER_, kVertex), fs = engine.compile(interop::GL_FRAGMENT_SHADER_, fragment);
		if (!vs || !fs) return 0;
		const GLuint made = interop::glCreateProgram();
		interop::glAttachShader(made, vs); interop::glAttachShader(made, fs); interop::glLinkProgram(made);
		interop::glDeleteShader(vs); interop::glDeleteShader(fs);
		GLint ok = 0; interop::glGetProgramiv(made, interop::GL_LINK_STATUS_, &ok);
		return ok ? made : 0;
	}
	bool start(dlss::Engine &engine)
	{
		if (started || failed) return started;
		failed = true; status = "unavailable (see the log)";
		int available = 0;
		if (engine.parameters) engine.parameters->Get(NVSDK_NGX_Parameter_VSR_Available, &available);
		auto result = NVSDK_NGX_Result_FAIL_FeatureNotSupported;
		if (available) result = NVSDK_NGX_D3D11_AllocateParameters(&parameters);
		if (NVSDK_NGX_SUCCEED(result))
		{
			NVSDK_NGX_Feature_Create_Params create{};
			result = NGX_D3D11_CREATE_VSR_EXT(engine.ctx.Get(), &feature, parameters, &create);
		}
		engine.log("video VSR: available=%d create=0x%08x", available, result);
		if (NVSDK_NGX_FAILED(result)) { if (!available) status = "unavailable: nvngx_vsr.dll missing next to the game, or not supported"; return false; }
		to_rgb = link(engine, kToRgb); to_planes = link(engine, kToPlanes);
		if (!to_rgb || !to_planes) { engine.log("video VSR: GL programs failed"); return false; }
		interop::glGenFramebuffers(1, &fbo);
		interop::glGenSamplers(1, &sampler);
		for (GLenum filter : { interop::GL_TEXTURE_MIN_FILTER_, interop::GL_TEXTURE_MAG_FILTER_ }) interop::glSamplerParameteri(sampler, filter, GL_LINEAR);
		for (GLenum wrap : { interop::GL_TEXTURE_WRAP_S_, interop::GL_TEXTURE_WRAP_T_ }) interop::glSamplerParameteri(sampler, wrap, interop::GL_CLAMP_TO_EDGE_);
		failed = false; started = true;
		return true;
	}
	void release_textures(HANDLE gl_device)
	{
		input.destroy(gl_device); output.destroy(gl_device);
		if (planes[0]) glDeleteTextures(3, planes);
		planes[0] = planes[1] = planes[2] = 0; width = height = 0;
	}
	bool ensure(dlss::Engine &engine, UINT w, UINT h)
	{
		if (width == w && height == h) return true;
		release_textures(engine.gl_device);
		if (!input.create(engine.device.Get(), engine.gl_device, kWidth, kHeight, DXGI_FORMAT_R8G8B8A8_UNORM) ||
			!output.create(engine.device.Get(), engine.gl_device, w, h, DXGI_FORMAT_R8G8B8A8_UNORM))
		{ engine.log("video VSR: shared texture creation failed"); failed = true; return false; }
		GLint old = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &old);
		glGenTextures(3, planes);
		for (GLuint plane : planes)
		{
			glBindTexture(GL_TEXTURE_2D, plane);
			interop::glTexStorage2D(GL_TEXTURE_2D, 1, 0x822A /* GL_R16 */, GLsizei(w), plane_height(h));
			for (GLenum filter : { interop::GL_TEXTURE_MIN_FILTER_, interop::GL_TEXTURE_MAG_FILTER_ }) interop::glTextureParameteri(plane, filter, GL_LINEAR);
			for (GLenum wrap : { interop::GL_TEXTURE_WRAP_S_, interop::GL_TEXTURE_WRAP_T_ }) interop::glTextureParameteri(plane, wrap, interop::GL_CLAMP_TO_EDGE_);
		}
		glBindTexture(GL_TEXTURE_2D, GLuint(old));
		width = w; height = h;
		engine.log("video VSR: %ux%u -> %ux%u", kWidth, kHeight, w, h);
		return true;
	}
	static GLsizei plane_height(UINT h) { return GLsizei((h * kPlaneHeight + kHeight / 2) / kHeight); }

	// A full-screen draw of ours: sources on units 13 to 15, targets on our framebuffer.
	void pass(GLuint program, std::initializer_list<GLuint> sources, std::initializer_list<GLuint> targets, GLsizei w, GLsizei h, GLuint vao)
	{
		const dlss::GlState saved;
		GLint old[3][2] = {}; int i = 0;
		interop::glUseProgram(program);
		const char *names[3] = { "uY", "uCr", "uCb" };
		for (GLuint source : sources)
		{
			interop::glActiveTexture(interop::GL_TEXTURE0_ + 13 + i);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &old[i][0]); glGetIntegerv(interop::GL_SAMPLER_BINDING_, &old[i][1]);
			glBindTexture(GL_TEXTURE_2D, source); interop::glBindSampler(GLuint(13 + i), sampler);
			interop::glUniform1i(interop::glGetUniformLocation(program, names[i]), 13 + i); ++i;
		}
		interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
		GLenum buffers[3] = { 0, 0, 0 }; int n = 0;
		for (GLuint target : targets) { buffers[n] = interop::GL_COLOR_ATTACHMENT0_ + n; interop::glFramebufferTexture2D(interop::GL_FRAMEBUFFER_, buffers[n], GL_TEXTURE_2D, target, 0); ++n; }
		interop::glDrawBuffers(n, buffers);
		glDisable(interop::GL_BLEND_); glDisable(interop::GL_DEPTH_TEST_); glDisable(interop::GL_CULL_FACE_);
		glDisable(interop::GL_SCISSOR_TEST_); glDisable(interop::GL_STENCIL_TEST_); glDisable(interop::GL_FRAMEBUFFER_SRGB_);
		glColorMask(1, 1, 1, 1);
		interop::glViewportIndexedf(0, 0, 0, float(w), float(h));
		interop::glBindVertexArray(vao);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		for (int k = 0; k < n; ++k) interop::glFramebufferTexture2D(interop::GL_FRAMEBUFFER_, buffers[k], GL_TEXTURE_2D, 0, 0);
		while (i-- > 0) { interop::glActiveTexture(interop::GL_TEXTURE0_ + 13 + i); glBindTexture(GL_TEXTURE_2D, GLuint(old[i][0])); interop::glBindSampler(GLuint(13 + i), GLuint(old[i][1])); }
	}
	// source: the game's planes. True when ours hold the enlarged frame.
	bool run(dlss::Engine &engine, const GLuint source[3], UINT w, UINT h)
	{
		if (!engine.ready || !start(engine) || !ensure(engine, w, h)) return false;
		HANDLE objects[2] = { input.object, output.object };
		if (!interop::wglDXLockObjectsNV(engine.gl_device, 2, objects)) { engine.log("video VSR: lock failed (%lu)", GetLastError()); failed = true; return false; }
		pass(to_rgb, { source[0], source[1], source[2] }, { input.gl }, kWidth, kHeight, engine.vao);
		interop::wglDXUnlockObjectsNV(engine.gl_device, 2, objects);
		NVSDK_NGX_D3D11_VSR_Eval_Params eval{};
		eval.pInput = input.d3d.Get(); eval.pOutput = output.d3d.Get();
		eval.InputSubrectSize = { kWidth, kHeight }; eval.OutputSubrectSize = { w, h };
		eval.QualityLevel = static_cast<NVSDK_NGX_VSR_QualityLevel>(quality);
		const auto result = NGX_D3D11_EVALUATE_VSR_EXT(engine.ctx.Get(), feature, parameters, &eval);
		if (!evaluated || NVSDK_NGX_FAILED(result)) engine.log("video VSR: evaluate=0x%08x quality %d", result, quality);
		if (NVSDK_NGX_FAILED(result)) { failed = true; status = "failed (see the log)"; return false; }
		evaluated = true;
		if (!interop::wglDXLockObjectsNV(engine.gl_device, 2, objects)) { failed = true; return false; }
		pass(to_planes, { output.gl }, { planes[0], planes[1], planes[2] }, GLsizei(w), plane_height(h), engine.vao);
		if (dump) { dump(input.gl, output.gl, w, h); dump = nullptr; }
		interop::wglDXUnlockObjectsNV(engine.gl_device, 2, objects);
		status = "working";
		return true;
	}
	// Before the engine shuts NGX and the shared device down.
	void stop(dlss::Engine &engine)
	{
		release_textures(engine.gl_device);
		if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature);
		if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
		if (fbo) interop::glDeleteFramebuffers(1, &fbo);
		if (to_rgb) interop::glDeleteProgram(to_rgb);
		if (to_planes) interop::glDeleteProgram(to_planes);
		*this = Enhancer{};
	}
};
}
