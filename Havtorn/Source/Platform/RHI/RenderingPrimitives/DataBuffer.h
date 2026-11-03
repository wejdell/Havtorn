// Copyright 2024 Team Havtorn. All Rights Reserved.

#pragma once

#include <Core.h>
#include <CoreTypes.h>
#include <EngineException.h>

#include <vector>
#include <string>

#include <d3d11.h>

namespace Havtorn
{
	class CRHI;

	enum class EDataBufferType : U8
	{
		None,
		Vertex = BIT(0),
		Index = BIT(1),
		Constant = BIT(2),
	};

	enum class EDataBufferUsage : U8
	{
		Default,
		Immutable,
		Dynamic
	};

	enum class EResourceCPUAccess : U32
	{
		None,
		CPUAccessWrite = BIT(16),
		CPUAccessRead = BIT(17),
	};

	class CDataBuffer
	{
	public:
		PLATFORM_API const static CDataBuffer Null;
		friend class CRenderStateManager;
		friend class CRenderManager;

		CDataBuffer() = default;
		~CDataBuffer() = default;

		PLATFORM_API void Release();

		PLATFORM_API void CreateBuffer(const std::string& bufferName, const CRHI* rhi, const U32 stride, const U32 instanceCount = 1, const void* subResourceData = nullptr, EDataBufferType bufferType = EDataBufferType::Constant, EDataBufferUsage usage = EDataBufferUsage::Dynamic, EResourceCPUAccess cpuAccess = EResourceCPUAccess::CPUAccessWrite);

		template<class T>
		void BindBuffer(const T& bufferData)
		{
			D3D11_MAPPED_SUBRESOURCE localBufferData;
			ZeroMemory(&localBufferData, sizeof(D3D11_MAPPED_SUBRESOURCE));
			const std::string errorMessage = Name + " could not be bound.";
			ENGINE_HR_MESSAGE(Context->Map(Buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &localBufferData), errorMessage.c_str());

			memcpy(localBufferData.pData, &bufferData, sizeof(T));
			Context->Unmap(Buffer, 0);
		}

		template<class T>
		void BindBuffer(const std::vector<T>& bufferData)
		{
			D3D11_MAPPED_SUBRESOURCE localBufferData;
			ZeroMemory(&localBufferData, sizeof(D3D11_MAPPED_SUBRESOURCE));
			const std::string errorMessage = Name + " could not be bound.";
			ENGINE_HR_MESSAGE(Context->Map(Buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &localBufferData), errorMessage.c_str());

			memcpy(localBufferData.pData, &bufferData[0], sizeof(T) * bufferData.size());
			Context->Unmap(Buffer, 0);
		}

		U32 GetStride() const;
		U32 GetOffset() const;
		PLATFORM_API std::string_view GetName() const;

	private:
		PLATFORM_API CDataBuffer(const std::string& name, ID3D11DeviceContext* context, ID3D11Buffer* buffer);

		std::string Name = "Null";
		ID3D11DeviceContext* Context = nullptr;
		ID3D11Buffer* Buffer = nullptr;
		U32 VertexBufferStride = 0;
		U32 VertexBufferOffset = 0;
	};
}
