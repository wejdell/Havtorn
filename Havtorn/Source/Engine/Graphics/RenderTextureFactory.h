// Copyright 2022 Team Havtorn. All Rights Reserved.

#pragma once

struct ID3D11Texture2D;

namespace Havtorn
{
	class CRHI;
	class CRenderTexture;
	class CStaticRenderTexture;
	class CGBuffer;
	
	class CRenderTextureFactory 
	{
	public:
		CRenderTextureFactory() = default;
		~CRenderTextureFactory() = default;
		bool Init(CRHI* rhi);
		// TODO.NW: Use render resource format instead of dxgi
		CRenderTexture CreateTexture(const char* textureName, SVector2<U16> size, DXGI_FORMAT format, bool cpuAccess = false);
		CRenderTexture CreateTexture(const char* textureName, ID3D11Texture2D* texture, bool cpuAccess = false);
		CRenderTexture CreateDepth(const char* textureName, SVector2<U16> size, DXGI_FORMAT format);

		ENGINE_API CRenderTexture CreateTextureFromData(const char* textureName, const SVector2<U16> size, const DXGI_FORMAT format, void* data, const U64 elementSize);
		ENGINE_API CStaticRenderTexture CreateStaticTexture(const std::string& filePath, const EAssetType assetType);

	private:
		CRHI* RHI = nullptr;
	};
}
