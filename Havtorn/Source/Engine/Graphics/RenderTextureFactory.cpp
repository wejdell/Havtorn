// Copyright 2022 Team Havtorn. All Rights Reserved.

#include "hvpch.h"
#include "RenderTextureFactory.h"
#include "GraphicsUtilities.h"
#include "Assets/AssetRegistry.h"

#include <RHI/RenderingPrimitives/RenderTexture.h>
#include <RHI/RenderingPrimitives/GBuffer.h>

#include <RHI/RHI.h>

namespace Havtorn
{
	HRESULT CreateShaderResourceViewFromAsset(ID3D11Device* device, const std::string& filePath, const EAssetType assetType, ID3D11ShaderResourceView** outShaderResourceView)
	{
		const U64 fileSize = UFileSystem::GetFileSize(filePath);
		char* data = new char[fileSize];

		UFileSystem::Deserialize(filePath, data, STATIC_U32(fileSize));

		ETextureFormat format = ETextureFormat::DDS;
		std::string fileData = {};

		if (assetType == EAssetType::Texture)
		{
			STextureFileHeader assetFile;
			assetFile.Deserialize(data);
			fileData = assetFile.Data;

			const STextureSourceData& sourceData = std::get<STextureSourceData>(assetFile.SourceData.Variant);
			format = sourceData.OriginalFormat;
		}
		else if (assetType == EAssetType::TextureCube)
		{
			STextureCubeFileHeader assetFile;
			assetFile.Deserialize(data);
			fileData = assetFile.Data;
			
			const STextureCubeSourceData& sourceData = std::get<STextureCubeSourceData>(assetFile.SourceData.Variant);
			format = sourceData.OriginalFormat;
		}

		DirectX::ScratchImage scratchImage;
		DirectX::TexMetadata metaData = {};
		
		switch (format)
		{
		case ETextureFormat::DDS:
			GetMetadataFromDDSMemory(reinterpret_cast<uint8_t*>(fileData.data()), fileData.size(), DirectX::DDS_FLAGS_NONE, metaData);
			LoadFromDDSMemory(reinterpret_cast<uint8_t*>(fileData.data()), fileData.size(), DirectX::DDS_FLAGS_NONE, &metaData, scratchImage);

			break;
		case ETextureFormat::TGA:
			GetMetadataFromTGAMemory(reinterpret_cast<uint8_t*>(fileData.data()), fileData.size(), DirectX::TGA_FLAGS_NONE, metaData);
			LoadFromTGAMemory(reinterpret_cast<uint8_t*>(fileData.data()), fileData.size(), DirectX::TGA_FLAGS_NONE, &metaData, scratchImage);
			break;
		}

		delete[] data;
		const DirectX::Image* image = scratchImage.GetImage(0, 0, 0);

		return DirectX::CreateShaderResourceView(device, image, scratchImage.GetImageCount(), metaData, outShaderResourceView);
	}


	HRESULT CreateShaderResourceViewFromSource(ID3D11Device* device, const std::string& filePath, ID3D11ShaderResourceView** outShaderResourceView)
	{
		DirectX::ScratchImage scratchImage;
		DirectX::TexMetadata metaData = {};

		const auto widePath = new wchar_t[filePath.length() + 1];
		std::ranges::copy(filePath, widePath);
		widePath[filePath.length()] = 0;

		ETextureFormat format = {};
		if (const std::string extension = UGeneralUtils::ExtractFileExtensionFromPath(filePath); extension == "dds")
			format = ETextureFormat::DDS;
		else if (extension == "tga")
			format = ETextureFormat::TGA;

		switch (format)
		{
		case ETextureFormat::DDS:
			GetMetadataFromDDSFile(widePath, DirectX::DDS_FLAGS_NONE, metaData);
			LoadFromDDSFile(widePath, DirectX::DDS_FLAGS_NONE, &metaData, scratchImage);

			break;
		case ETextureFormat::TGA:
			GetMetadataFromTGAFile(widePath, DirectX::TGA_FLAGS_NONE, metaData);
			LoadFromTGAFile(widePath, DirectX::TGA_FLAGS_NONE, &metaData, scratchImage);
			break;
		}
		delete[] widePath;
		const DirectX::Image* image = scratchImage.GetImage(0, 0, 0);

		return DirectX::CreateShaderResourceView(device, image, scratchImage.GetImageCount(), metaData, outShaderResourceView);
	}

	bool CRenderTextureFactory::Init(CRHI* rhi)
	{
		RHI = rhi;
		return true;
	}

	CRenderTexture CRenderTextureFactory::CreateTexture(const char* textureName, SVector2<U16> size, DXGI_FORMAT format, bool cpuAccess)
	{
		D3D11_TEXTURE2D_DESC textureDesc = { 0 };
		textureDesc.Width = size.X;
		textureDesc.Height = size.Y;
		textureDesc.MipLevels = 1;
		textureDesc.ArraySize = 1;
		textureDesc.Format = format;
		textureDesc.SampleDesc.Count = 1;
		textureDesc.SampleDesc.Quality = 0;
		textureDesc.Usage = cpuAccess ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
		textureDesc.BindFlags = cpuAccess ? 0 : D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		textureDesc.CPUAccessFlags = cpuAccess ? D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE : 0;
		textureDesc.MiscFlags = 0;

		ID3D11Texture2D* texture;
		ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateTexture2D(&textureDesc, nullptr, &texture), "Could not create Fullscreen Texture2D");

		CRenderTexture returnTexture;
		returnTexture = CreateTexture(textureName, texture, cpuAccess);

		if (!cpuAccess)
		{
			ID3D11ShaderResourceView* shaderResource;
			ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateShaderResourceView(texture, nullptr, &shaderResource), "Could not create Fullscreen Shader Resource View.");
			returnTexture.ShaderResource = shaderResource;
		}

		returnTexture.CPUAccess = cpuAccess;
		return returnTexture;
	}

	CRenderTexture CRenderTextureFactory::CreateTexture(const char* textureName, ID3D11Texture2D* texture, bool cpuAccess)
	{
		CRenderViewport viewport = {};
		if (texture)
		{
			D3D11_TEXTURE2D_DESC textureDescription;
			texture->GetDesc(&textureDescription);
			viewport = CRenderViewport(RHI, 0.0f, 0.0f, STATIC_F32(textureDescription.Width), STATIC_F32(textureDescription.Height), 0.0f, 1.0f);
		}

		CRenderTexture returnTexture;
		returnTexture.Name = textureName;
		returnTexture.Context = RHI->GetContext();
		returnTexture.Texture = texture;

		if (!cpuAccess)
		{
			ID3D11RenderTargetView* renderTarget;
			ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateRenderTargetView(texture, nullptr, &renderTarget), "Could not create Fullcreen Render Target View.");
			returnTexture.RenderTarget = renderTarget;
		}

		returnTexture.Viewport = viewport;

		return returnTexture;
	}

	CRenderTexture CRenderTextureFactory::CreateDepth(const char* textureName, SVector2<U16> size, DXGI_FORMAT format)
	{
		DXGI_FORMAT stencilViewFormat = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT shaderResourceViewFormat = DXGI_FORMAT_UNKNOWN;

		switch (format)
		{
		case DXGI_FORMAT_R24G8_TYPELESS:
			stencilViewFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
			shaderResourceViewFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
			break;
		case DXGI_FORMAT_R32_TYPELESS:
			stencilViewFormat = DXGI_FORMAT_D32_FLOAT;
			shaderResourceViewFormat = DXGI_FORMAT_R32_FLOAT;
			break;
		default:
			break;
		}

		D3D11_TEXTURE2D_DESC depthStencilDesc = { 0 };
		depthStencilDesc.Width = size.X;
		depthStencilDesc.Height = size.Y;
		depthStencilDesc.MipLevels = 1;
		depthStencilDesc.ArraySize = 1;
		depthStencilDesc.Format = format;
		depthStencilDesc.SampleDesc.Count = 1;
		depthStencilDesc.SampleDesc.Quality = 0;
		depthStencilDesc.Usage = D3D11_USAGE_DEFAULT;
		depthStencilDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
		depthStencilDesc.CPUAccessFlags = 0;
		depthStencilDesc.MiscFlags = 0;

		D3D11_DEPTH_STENCIL_VIEW_DESC depthStencilViewDesc;
		depthStencilViewDesc.Format = stencilViewFormat;
		depthStencilViewDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
		depthStencilViewDesc.Texture2D.MipSlice = 0;
		depthStencilViewDesc.Flags = 0;

		D3D11_SHADER_RESOURCE_VIEW_DESC shaderResourceViewDesc;
		shaderResourceViewDesc.Format = shaderResourceViewFormat;
		shaderResourceViewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		shaderResourceViewDesc.Texture2D.MostDetailedMip = 0;
		shaderResourceViewDesc.Texture2D.MipLevels = 1;

		ID3D11Texture2D* depthStencilBuffer;
		ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateTexture2D(&depthStencilDesc, nullptr, &depthStencilBuffer), "Texture could not be created.");
		ID3D11DepthStencilView* depthStencilView;
		ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateDepthStencilView(depthStencilBuffer, &depthStencilViewDesc, &depthStencilView), "Depth could not be created.");
		ID3D11ShaderResourceView* shaderResource;
		ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateShaderResourceView(depthStencilBuffer, &shaderResourceViewDesc, &shaderResource), "Depth Shader Resource could not be created.");

		CRenderViewport viewport = CRenderViewport(RHI, 0.0f, 0.0f, STATIC_F32(size.X), STATIC_F32(size.Y), 0.0f, 1.0f);

		CRenderTexture returnDepth;
		returnDepth.Name = textureName;
		returnDepth.IsRenderTexture = false;
		returnDepth.Context = RHI->GetContext();
		returnDepth.Texture = depthStencilBuffer;
		returnDepth.Depth = depthStencilView;
		returnDepth.ShaderResource = shaderResource;
		returnDepth.Viewport = viewport;
		return returnDepth;
	}

	CRenderTexture CRenderTextureFactory::CreateTextureFromData(const char* textureName, const SVector2<U16> size, const DXGI_FORMAT format, void* data, const U64 elementSize)
	{
		D3D11_TEXTURE2D_DESC textureDesc = { 0 };
		textureDesc.Width = size.X;
		textureDesc.Height = size.Y;
		textureDesc.MipLevels = 1;
		textureDesc.ArraySize = 1;
		textureDesc.Format = format;
		textureDesc.SampleDesc.Count = 1;
		textureDesc.SampleDesc.Quality = 0;
		textureDesc.Usage = D3D11_USAGE_DEFAULT;
		textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;;
		textureDesc.CPUAccessFlags = 0;
		textureDesc.MiscFlags = 0;

		D3D11_SUBRESOURCE_DATA textureData = { 0 };
		textureData.pSysMem = data;
		textureData.SysMemPitch = size.X * STATIC_U32(elementSize);
		textureData.SysMemSlicePitch = 0;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc;
		srvDesc.Format = format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MostDetailedMip = 0;
		srvDesc.Texture2D.MipLevels = 1;

		ID3D11Texture2D* textureBuffer;
		ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateTexture2D(&textureDesc, &textureData, &textureBuffer), "Texture could not be created.");
		ID3D11ShaderResourceView* shaderResource;
		ENGINE_HR_MESSAGE(RHI->GetDevice()->CreateShaderResourceView(textureBuffer, &srvDesc, &shaderResource), "Noise Shader Resource View could not be created.");

		CRenderTexture returnTexture = CreateTexture(textureName, textureBuffer);
		returnTexture.ShaderResource = shaderResource;
		return returnTexture;
	}

	CStaticRenderTexture CRenderTextureFactory::CreateStaticTexture(const std::string& filePath, const EAssetType assetType)
	{
		CStaticRenderTexture returnTexture;
		returnTexture.Name = UGeneralUtils::ExtractFileBaseNameFromPath(filePath);
		returnTexture.Context = RHI->GetContext();
		ENGINE_HR_MESSAGE(CreateShaderResourceViewFromAsset(RHI->GetDevice(), filePath, assetType, &returnTexture.ShaderResource), "SRV could not be created from %s", filePath.c_str());
		return std::move(returnTexture);
	}
}
