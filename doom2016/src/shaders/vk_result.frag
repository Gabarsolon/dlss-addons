#version 450
// The DLSS picture, optionally sharpened, into the game's resolved image. The filter works on compressed
// brightness, fades out at hard edges and never goes beyond the neighbours: anything else brings back the steps
// that DLSS removed from thin bright lines.
layout(set = 0, binding = 0) uniform sampler2D uColor;
layout(push_constant) uniform Push { float strength; } pc;
layout(location = 0) out vec4 oColor;
float peak(vec3 v) { return max(v.r, max(v.g, v.b)); }
vec3 at(ivec2 p, ivec2 top) { vec3 v = max(texelFetch(uColor, clamp(p, ivec2(0), top), 0).rgb, vec3(0.0)); return v / (1.0 + peak(v)); }
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy), top = textureSize(uColor, 0) - 1;
	vec3 color = max(texelFetch(uColor, p, 0).rgb, vec3(0.0));
	if (pc.strength > 0.001) {
		vec3 c = at(p, top), n = at(p + ivec2(0, 1), top), s = at(p - ivec2(0, 1), top), e = at(p + ivec2(1, 0), top), w = at(p - ivec2(1, 0), top);
		vec3 lo = min(c, min(min(n, s), min(e, w))), hi = max(c, max(max(n, s), max(e, w)));
		float edge = peak(hi - lo) / max(peak(hi), 1e-4), amount = 2.0 * pc.strength * clamp(1.0 - 2.0 * edge, 0.0, 1.0);
		c = clamp(c + amount * (c - 0.25 * (n + s + e + w)), lo, hi);
		if (amount > 0.0) color = c / max(1.0 - peak(c), 1e-3);
	}
	oColor = vec4(color, 1.0);
}
