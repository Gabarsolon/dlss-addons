// Preserve the packed RGB8 normal decoding when an HDR profile upgrades the
// G-buffer to half float. Bind an exact float32 reconstruction for lighting;
// the source buffer remains untouched for other game passes.
#pragma once
const char kHdrNormalsSource[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Filtered : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w, h; Source.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    Filtered[id.xy] = round(saturate(Source.Load(int3(id.xy, 0))) * 255.0) / 255.0;
}
)";
ID3D11ComputeShader *g_hdr_normals_shader = nullptr;
ID3D11Texture2D *g_hdr_normals_copy = nullptr;
ID3D11UnorderedAccessView *g_hdr_normals_uav = nullptr;
ID3D11ShaderResourceView *g_hdr_normals_srv = nullptr, *g_hdr_normals_original = nullptr;
UINT g_hdr_normals_width = 0, g_hdr_normals_height = 0;
uint64_t g_hdr_normals_frame = ~0ull, g_hdr_normals_source = 0;

void restore_hdr_normal_view(ID3D11DeviceContext *context)
{
	if (g_hdr_normals_original == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
	ID3D11ShaderResourceView *current = nullptr;
	context->PSGetShaderResources(1, 1, &current);
	if (current == g_hdr_normals_srv)
		context->PSSetShaderResources(1, 1, &g_hdr_normals_original);
	release(current);
	release(g_hdr_normals_original);
}

void use_hdr_normal_view(ID3D11DeviceContext *context, uint32_t hash)
{
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE ||
		g_device == nullptr || g_clean_state == nullptr || g_output_format != DXGI_FORMAT_R16G16B16A16_FLOAT) return;
	ID3D11ShaderResourceView *views[4] = {};
	context->PSGetShaderResources(0, 4, views);
	ID3D11Resource *normal = nullptr;
	do
	{
		if (views[0] == nullptr || views[1] == nullptr || views[2] == nullptr || views[3] == nullptr) break;
		D3D11_SHADER_RESOURCE_VIEW_DESC normal_view = {}, material_view = {}, albedo_view = {}, depth_view = {};
		views[1]->GetDesc(&normal_view); views[3]->GetDesc(&material_view);
		views[0]->GetDesc(&albedo_view); views[2]->GetDesc(&depth_view);
		if (normal_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || normal_view.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
			material_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || material_view.Format != DXGI_FORMAT_R8G8B8A8_UNORM ||
			albedo_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || albedo_view.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
			depth_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || depth_view.Format != DXGI_FORMAT_R32_FLOAT) break;
		views[1]->GetResource(&normal);
		D3D11_TEXTURE2D_DESC desc = {};
		static_cast<ID3D11Texture2D *>(normal)->GetDesc(&desc);
		if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1 ||
			normal_view.Texture2D.MostDetailedMip != 0 || desc.Width != g_fxaa_width || desc.Height != g_fxaa_height) break;
		if (g_hdr_normals_shader == nullptr)
		{
			ID3DBlob *code = nullptr;
			if (FAILED(D3DCompile(kHdrNormalsSource, sizeof(kHdrNormalsSource), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, nullptr))) break;
			const HRESULT result = g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_hdr_normals_shader);
			release(code);
			if (FAILED(result)) break;
		}
		if (g_hdr_normals_width != desc.Width || g_hdr_normals_height != desc.Height)
		{
			release(g_hdr_normals_srv); release(g_hdr_normals_uav); release(g_hdr_normals_copy);
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE; desc.Usage = D3D11_USAGE_DEFAULT;
			desc.CPUAccessFlags = desc.MiscFlags = 0;
			HRESULT result = g_device->CreateTexture2D(&desc, nullptr, &g_hdr_normals_copy);
			if (SUCCEEDED(result)) result = g_device->CreateUnorderedAccessView(g_hdr_normals_copy, nullptr, &g_hdr_normals_uav);
			if (SUCCEEDED(result)) result = g_device->CreateShaderResourceView(g_hdr_normals_copy, nullptr, &g_hdr_normals_srv);
			if (FAILED(result))
			{
				log_line("HDR normal precision: resource creation failed 0x%08x", result);
				break;
			}
			g_hdr_normals_width = desc.Width; g_hdr_normals_height = desc.Height;
			g_hdr_normals_frame = ~0ull;
			log_line("HDR normal precision: float32 RGB8 reconstruction at %ux%u, reader=%08x", desc.Width, desc.Height, hash);
		}
		if (g_hdr_normals_frame != g_frame || g_hdr_normals_source != reinterpret_cast<uint64_t>(normal))
		{
			CleanState clean(context);
			if (clean.context == nullptr) break;
			context->CSSetShader(g_hdr_normals_shader, nullptr, 0);
			context->CSSetShaderResources(0, 1, &views[1]);
			context->CSSetUnorderedAccessViews(0, 1, &g_hdr_normals_uav, nullptr);
			context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);
			g_hdr_normals_frame = g_frame;
			g_hdr_normals_source = reinterpret_cast<uint64_t>(normal);
		}
		g_hdr_normals_original = views[1]; views[1] = nullptr;
		context->PSSetShaderResources(1, 1, &g_hdr_normals_srv);
	} while (false);
	release(normal);
	for (auto *&view : views) release(view);
}
