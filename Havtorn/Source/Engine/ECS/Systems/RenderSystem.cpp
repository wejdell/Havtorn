// Copyright 2022 Team Havtorn. All Rights Reserved.

#include "RenderSystem.h"
#include "Engine.h"
#include "Scene/World.h"
#include "Scene/Scene.h"
#include "ECS/ECSInclude.h"
#include "Graphics/RenderManager.h"
#include "Graphics/RenderGraph.h"
#include "Graphics/RenderResourceRegistry.h"
#include "ECS/ComponentAlgo.h"
#include "Input/Input.h"
#include "Input/InputMapper.h"
#include "Assets/AssetRegistry.h"

#include <MathTypes/Sphere.h>
#include <MathTypes/Frustum.h>

#include <Graphics/Debug/DebugDrawUtility.h>

namespace Havtorn
{
	CRenderSystem::CRenderSystem(CRenderManager* renderManager, CWorld* world)
		: ISystem()
		, RenderManager(renderManager)
		, World(world)
	{
		StateManager = &RenderManager->GetRenderStateManager();
		AssetRegistry = GEngine::GetAssetRegistry();
		GEngine::GetInput()->GetActionDelegate(EInputActionEvent::FreezeRendering).AddMember(this, &CRenderSystem::FreezeRendering);
	}

	void CRenderSystem::Update(std::vector<Ptr<CScene>>& scenes)
	{
		const bool isInPlayingPlayState = World->GetWorldPlayState() == EWorldPlayState::Playing;
		
		// Render View Pre-Pass
		// TODO.NW: Unify?
		std::vector<SCameraData> activeCameras = {};
		for (Ptr<CScene>& scene : scenes)
		{
			std::vector<SCameraComponent*> cameraComponents = scene->GetComponents<SCameraComponent>();
			
			for (SCameraComponent* cameraComponent : cameraComponents)
			{
				if (cameraComponent->IsActive)
				{
					RenderManager->RequestRenderView(cameraComponent->Owner.GUID);
					
					SCameraData data;
					data.TransformComponent = scene->GetComponent<STransformComponent>(cameraComponent->Owner);
					data.CameraComponent = cameraComponent;
					activeCameras.push_back(data);
				}
				else
				{
					RenderManager->UnrequestRenderView(cameraComponent->Owner.GUID);
				}
			}
		}

		for (const SCameraData& cameraData : activeCameras)
		{
			SEntity& cameraEntity = cameraData.CameraComponent->Owner;	
			SRenderView* renderView = RenderManager->GetRenderView(cameraEntity.GUID);

			for (Ptr<CScene>& scene : scenes)
			{
				if (IsUpdatingDebugFrustum)
				{
					// TODO.NW: This is hacky but I didn't want to save last frame's value. Should clean this up for the actual freeze render logic though.
					// It should also only track only the one master camera.
					DebugFrustum = SFrustum(cameraData.TransformComponent->Transform.GetMatrix(), cameraData.CameraComponent->ProjectionMatrix);
				}
				else
				{
					// TODO.NW: Add debug draw function that takes a frustum and draws only that (separate from draw camera)
					SFrustumConstituents constituents = DebugFrustum.GetConstituents();
					GDebugDraw::AddLine(constituents.Vertices[0], constituents.Vertices[1], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[0], constituents.Vertices[3], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[0], constituents.Vertices[4], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[2], constituents.Vertices[1], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[2], constituents.Vertices[3], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[1], constituents.Vertices[5], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[3], constituents.Vertices[7], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[6], constituents.Vertices[7], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[6], constituents.Vertices[5], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[6], constituents.Vertices[2], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[4], constituents.Vertices[5], SColor::Magenta, 0.0f);
					GDebugDraw::AddLine(constituents.Vertices[4], constituents.Vertices[7], SColor::Magenta, 0.0f);
				}

				ProcessRenderView(renderView, scene.get(), { cameraData.TransformComponent->Transform.GetMatrix(), cameraData.CameraComponent->ProjectionMatrix }, false);
			}

			// TODO.NW: Skip editor data if Game view mode is active as well
			RenderManager->AddDefaultPasses(renderView, !isInPlayingPlayState && cameraEntity == World->GetMainCamera());
		}
	}

	SSceneLightCollection CRenderSystem::GatherActiveLights(CScene* scene, const bool doCulling, const SFrustum& viewFrustum) const
	{
		// TODO.NW: Consider implementing cascaded shadow maps
		// https://learnopengl.com/Guest-Articles/2021/CSM
		// https://developer.download.nvidia.com/SDK/10.5/opengl/src/cascaded_shadow_maps/doc/cascaded_shadow_maps.pdf

		std::vector<SDirectionalLightComponent*> directionalLights;
		std::vector<SFrustum> directionalLightCullGeometry;
		for (SDirectionalLightComponent* directionalLightComp : scene->GetComponents<SDirectionalLightComponent>())
		{
			if (!SComponent::IsValid(directionalLightComp) || !directionalLightComp->IsActive)
				continue;

			// Additional Validation
			{
				const SEntity& closestEnvironmentLightEntity = UComponentAlgo::GetClosestEntity3D(directionalLightComp->Owner, scene->GetComponents<SEnvironmentLightComponent>(), scene);
				const SEnvironmentLightComponent* environmentLightComp = scene->GetComponent<SEnvironmentLightComponent>(closestEnvironmentLightEntity);
				if (!SComponent::IsValid(environmentLightComp))
					continue;

				// Will be unrequested when the environment light component unloads
				const STextureCubeAsset* cubemapTextureAsset = AssetRegistry->RequestAssetData<STextureCubeAsset>(environmentLightComp->AssetReference, environmentLightComp->Owner.GUID);
				if (cubemapTextureAsset == nullptr)
					continue;
			}

			if (!doCulling)
			{
				directionalLights.push_back(directionalLightComp);
				continue;
			}

			// TODO.NW: We can do a cheaper test of orthographic frustum (light frustum) vs perspective frustum (camera frustum)
			// by taking the camera frustum vertices into the light frustum NDC space (through view-perspective matrix multiplication)
			// and thereby doing way fewer axis tests, which might be more performant. Implement a function for this.
			const SFrustum lightFrustum = SFrustum(directionalLightComp->ShadowmapView.ShadowViewMatrix, directionalLightComp->ShadowmapView.ShadowProjectionMatrix);
			if (viewFrustum.Intersects(lightFrustum))
			{
				directionalLights.push_back(directionalLightComp);
				directionalLightCullGeometry.push_back(lightFrustum);
			}
		}

		std::vector<SPointLightComponent*> pointLights;
		std::vector<SSphere> pointLightCullGeometry;
		for (SPointLightComponent* pointLightComp : scene->GetComponents<SPointLightComponent>())
		{
			if (!SComponent::IsValid(pointLightComp) || !pointLightComp->IsActive)
				continue;
			
			// Additional Validation
			{
				const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(pointLightComp);
				if (!SComponent::IsValid(transformComp))
					continue;
			}

			if (!doCulling)
			{
				pointLights.push_back(pointLightComp);
				continue;
			}

			const STransformComponent* pointLightTransform = scene->GetComponent<STransformComponent>(pointLightComp);
			if (!SComponent::IsValid(pointLightTransform))
				continue;

			const SSphere lightBoundingSphere = SSphere(pointLightTransform->Transform.GetMatrix().GetTranslation(), pointLightComp->Range);
			if (viewFrustum.Intersects(lightBoundingSphere))
			{
				pointLights.push_back(pointLightComp);
				pointLightCullGeometry.push_back(lightBoundingSphere);
			}
		}

		std::vector<SSpotLightComponent*> spotlights;
		std::vector<SFrustum> spotlightCullGeometry;
		for (SSpotLightComponent* spotLightComp : scene->GetComponents<SSpotLightComponent>())
		{
			if (!SComponent::IsValid(spotLightComp) || !spotLightComp->IsActive)
				continue;

			// Additional Validation
			{
				const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(spotLightComp);
				if (!SComponent::IsValid(transformComp))
					continue;
			}

			if (!doCulling)
			{
				spotlights.push_back(spotLightComp);
				continue;
			}

			// TODO.NW: Consider a bounding sphere instead
			const SFrustum lightFrustum = SFrustum(spotLightComp->ShadowmapView.ShadowViewMatrix, spotLightComp->ShadowmapView.ShadowProjectionMatrix);
			if (viewFrustum.Intersects(lightFrustum))
			{
				spotlights.push_back(spotLightComp);
				spotlightCullGeometry.push_back(lightFrustum);
			}
		}

		return SSceneLightCollection
		{
			.DirectionalLights = directionalLights,
			.PointLights = pointLights,
			.Spotlights = spotlights,

			.DirectionalLightCullGeometry = directionalLightCullGeometry,
			.PointLightCullGeometry = pointLightCullGeometry,
			.SpotlightCullGeometry = spotlightCullGeometry
		};
	}

	void CRenderSystem::ProcessRenderView(SRenderView* renderView, CScene* scene, const SViewData& viewData, const bool doCulling) const
	{
		if (renderView == nullptr || scene == nullptr)
			return;

		renderView->ViewMatrix = viewData.ViewMatrix;
		renderView->ProjectionMatrix = viewData.ProjectionMatrix;

		const SVector2<F32> shadowAtlasResolution = RenderManager->GetShadowAtlasResolution();
		const F32 shadowTestTolerance = RenderManager->GetShadowTestTolerance();

		const SFrustum cameraFrustum = doCulling ? SFrustum(viewData.ViewMatrix, viewData.ProjectionMatrix) : SFrustum(SMatrix::Identity, SMatrix::Identity);
		const SSceneLightCollection lights = GatherActiveLights(scene, doCulling, cameraFrustum); 
		const SEntity& editorRenderExemptEntity = GEngine::GetWorld()->GetEditorRenderExemptEntity();

		for (const SDirectionalLightComponent* directionalLightComp : lights.DirectionalLights)
		{
			ProcessDirectionalLight(renderView, scene, directionalLightComp, shadowAtlasResolution, shadowTestTolerance);
		}

		for (const SPointLightComponent* pointLightComp : lights.PointLights)
		{
			ProcessPointLight(renderView, scene, pointLightComp, shadowAtlasResolution, shadowTestTolerance);
		}

		for (const SSpotLightComponent* spotlightComp : lights.Spotlights)
		{
			ProcessSpotlight(renderView, scene, spotlightComp, shadowAtlasResolution, shadowTestTolerance);
		}

		for (const SStaticMeshComponent* staticMeshComponent : scene->GetComponents<SStaticMeshComponent>())
		{
			ProcessStaticMesh(renderView, scene, staticMeshComponent, doCulling, cameraFrustum, lights, editorRenderExemptEntity);
		}

		for (const SSkeletalMeshComponent* skeletalMeshComponent : scene->GetComponents<SSkeletalMeshComponent>())
		{
			ProcessSkeletalMesh(renderView, scene, skeletalMeshComponent, doCulling, cameraFrustum, lights, editorRenderExemptEntity);
		}

		for (const SDecalComponent* decalComponent : scene->GetComponents<SDecalComponent>())
		{
			ProcessDecal(renderView, scene, decalComponent, doCulling, cameraFrustum);
		}

		for (const SSpriteComponent* spriteComp : scene->GetComponents<SSpriteComponent>())
		{
			ProcessSprite(renderView, scene, spriteComp, doCulling, cameraFrustum);
		}

		for (const SUICanvasComponent* uiCanvasComp : scene->GetComponents<SUICanvasComponent>())
		{
			ProcessUICanvas(renderView, scene, uiCanvasComp);
		}

		// TODO.NW: Do we need to find just one closest environmentlight from all of the scenes?
		{
			const SEntity& closestEnvironmentLightEntity = UComponentAlgo::GetClosestEntity3D(viewData.ViewMatrix, scene->GetComponents<SEnvironmentLightComponent>(), scene);
			if (closestEnvironmentLightEntity.IsValid())
			{
				const SEnvironmentLightComponent* environmentLightComp = scene->GetComponent<SEnvironmentLightComponent>(closestEnvironmentLightEntity);
				if (SComponent::IsValid(environmentLightComp))
				{
					STextureCubeAsset* asset = AssetRegistry->RequestAssetData<STextureCubeAsset>(environmentLightComp->AssetReference, environmentLightComp->Owner.GUID);
					if (asset != nullptr)
					{
						renderView->SkyboxCubemapTextureHandle = renderView->RenderResourceRegistry->DeclareRenderTexture(&asset->RenderTexture, renderView->RenderViewID);
					}
				}
			}
		}
	}

	void CRenderSystem::ProcessDirectionalLight(SRenderView* renderView, CScene* scene, const SDirectionalLightComponent* lightComponent, const SVector2<F32>& shadowAtlasResolution, const F32 shadowTestTolerance) const
	{
		// Validation happened in GatherActiveLights
		const SEntity& closestEnvironmentLightEntity = UComponentAlgo::GetClosestEntity3D(lightComponent->Owner, scene->GetComponents<SEnvironmentLightComponent>(), scene);
		const SEnvironmentLightComponent* environmentLightComp = scene->GetComponent<SEnvironmentLightComponent>(closestEnvironmentLightEntity);
		STextureCubeAsset* cubemapTextureAsset = AssetRegistry->RequestAssetData<STextureCubeAsset>(environmentLightComp->AssetReference, environmentLightComp->Owner.GUID);

		const SVolumetricLightComponent* volumetricLightComp = scene->GetComponent<SVolumetricLightComponent>(lightComponent);
		const bool hasActiveVolumetricLightComp = SComponent::IsValid(volumetricLightComp) && volumetricLightComp->IsActive;

		const auto& [bufferData, viewportIndices] = ProcessShadowmapBufferData({ lightComponent->ShadowmapView }, shadowAtlasResolution, shadowTestTolerance);

		renderView->DrawData.DirectionalLightDrawData.emplace_back(SDirectionalLightDrawData
			{
				// Filled by mesh processing
				.ShadowCasterData = {},
				// Negate the direction going into the shaders
				.LightBufferData = { .ToDirectionalLight = -lightComponent->Direction, .DirectionalLightColor = lightComponent->Color },
				.ShadowmapBufferData = bufferData[0],
				.VolumetricBufferData = ProcessVolumetricLightData(volumetricLightComp),
				.CubemapTextureHandle = renderView->RenderResourceRegistry->DeclareRenderTexture(&cubemapTextureAsset->RenderTexture, renderView->RenderViewID),
				.ShadowmapViewportIndex = viewportIndices[0],
				.RenderVolumetrics = hasActiveVolumetricLightComp
			});
	}

	void CRenderSystem::ProcessPointLight(SRenderView* renderView, CScene* scene, const SPointLightComponent* lightComponent, const SVector2<F32>& shadowAtlasResolution, const F32 shadowTestTolerance) const
	{
		const SVolumetricLightComponent* volumetricLightComp = scene->GetComponent<SVolumetricLightComponent>(lightComponent);
		const bool hasActiveVolumetricLightComp = SComponent::IsValid(volumetricLightComp) && volumetricLightComp->IsActive;

		const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(lightComponent);
		const SMatrix transformMatrix = transformComp->Transform.GetMatrix();
		const SVector translation = transformMatrix.GetTranslation();

		const auto& [bufferData, viewportIndices] = ProcessShadowmapBufferData({ lightComponent->ShadowmapViews.begin(), lightComponent->ShadowmapViews.end() }, shadowAtlasResolution, shadowTestTolerance);
		std::array<SShadowmapBufferData, 6> bufferDataArray;
		std::copy(bufferData.begin(), bufferData.end(), bufferDataArray.begin());
		
		renderView->DrawData.PointLightDrawData.emplace_back(SPointLightDrawData
			{
				// Filled by mesh processing
				.ShadowCasterData = {},
				.LightBufferData = {.ToWorldFromObject = transformComp->Transform.GetMatrix(), .ColorAndIntensity = lightComponent->ColorAndIntensity, .PositionAndRange = SVector4(translation, lightComponent->Range)},
				.ShadowmapBufferData = bufferDataArray,
				.VolumetricBufferData = ProcessVolumetricLightData(volumetricLightComp),
				.ShadowmapViewportIndex = viewportIndices[0],
				.RenderVolumetrics = hasActiveVolumetricLightComp
			});
	}

	void CRenderSystem::ProcessSpotlight(SRenderView* renderView, CScene* scene, const SSpotLightComponent* lightComponent, const SVector2<F32>& shadowAtlasResolution, const F32 shadowTestTolerance) const
	{
		const SVolumetricLightComponent* volumetricLightComp = scene->GetComponent<SVolumetricLightComponent>(lightComponent);
		const bool hasActiveVolumetricLightComp = SComponent::IsValid(volumetricLightComp) && volumetricLightComp->IsActive;

		const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(lightComponent);
		const SMatrix transformMatrix = transformComp->Transform.GetMatrix();
		const SVector translation = transformMatrix.GetTranslation();

		const auto& [bufferData, viewportIndices] = ProcessShadowmapBufferData({ lightComponent->ShadowmapView }, shadowAtlasResolution, shadowTestTolerance);

		renderView->DrawData.SpotlightDrawData.emplace_back(SSpotlightDrawData
			{
				// Filled by mesh processing
				.ShadowCasterData = {},
				.PointLightBufferData = {.ToWorldFromObject = transformComp->Transform.GetMatrix(), .ColorAndIntensity = lightComponent->ColorAndIntensity, .PositionAndRange = SVector4(translation, lightComponent->Range)},
				.SpotlightBufferData = SSpotLightBufferData
				{
					.ColorAndIntensity = lightComponent->ColorAndIntensity,
					.PositionAndRange = SVector4(translation, lightComponent->Range),
					.Direction = lightComponent->Direction,
					.DirectionNormal1 = lightComponent->DirectionNormal1,
					.DirectionNormal2 = lightComponent->DirectionNormal2,
					.OuterAngle = lightComponent->OuterAngle,
					.InnerAngle = lightComponent->InnerAngle
				},
				.ShadowmapBufferData = bufferData[0],
				.VolumetricBufferData = ProcessVolumetricLightData(volumetricLightComp),
				.ShadowmapViewportIndex = viewportIndices[0],
				.RenderVolumetrics = hasActiveVolumetricLightComp
			});
	}

	void CRenderSystem::ProcessStaticMesh(SRenderView* renderView, CScene* scene, const SStaticMeshComponent* meshComponent, const bool doCulling, const SFrustum& viewFrustum, const SSceneLightCollection& sceneLights, const SEntity& editorRenderExemptEntity) const
	{
		const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(meshComponent);
		SMaterialComponent* materialComp = scene->GetComponent<SMaterialComponent>(meshComponent);

		if (!SComponent::IsValid(meshComponent) || !SComponent::IsValid(transformComp) || !SComponent::IsValid(materialComp))
			return;

		SStaticMeshAsset* asset = AssetRegistry->RequestAssetData<SStaticMeshAsset>(meshComponent->AssetReference, meshComponent->Owner.GUID);
		if (asset == nullptr)
			return;

		const bool deferCommand = meshComponent->Owner == editorRenderExemptEntity;
		U32 drawID = meshComponent->AssetReference.UID + UComponentAlgo::CalculateAggregateMaterialID(materialComp);
		if (deferCommand)
			drawID = CRenderManager::SkipEditorRenderDrawID;

		// TODO.NW: Consider making a utility function along the lines of GetBoundingSphere(asset, transformMatrix);
		const SMatrix& transformMatrix = transformComp->Transform.GetMatrix();
		// NW: This seems to give the right results, notice the Hadamard multiplication between bounds vector and scale
		const F32 radius = ((asset->BoundsMax - asset->BoundsMin) * transformMatrix.GetScale()).Size();
		const SSphere meshBoundingSphere = SSphere((SVector4(asset->BoundsCenter, 1.0f) * transformMatrix).ToVector3(), radius);

		// TODO.NW: Figure out where to put this
		if (materialComp->AssetReferences.size() != asset->NumberOfMaterials)
			materialComp->AssetReferences.resize(asset->NumberOfMaterials, SAssetReference("Resources/M_MeshPreview.hva"));

		std::vector<SGraphicsMaterialAsset*> materialAssets = AssetRegistry->RequestAssetData<SGraphicsMaterialAsset>(materialComp->AssetReferences, materialComp->Owner.GUID);

		if (SStaticMeshDrawData* drawData = ProcessStaticGeometry(renderView, asset->DrawCallData, materialAssets,
			sceneLights, doCulling, meshBoundingSphere, viewFrustum, transformMatrix, drawID, meshComponent->AssetReference.UID, materialComp->Owner.GUID))
		{
			drawData->Transforms.push_back(transformMatrix);
			drawData->Entities.push_back(meshComponent->Owner);
		}
	}

	void CRenderSystem::ProcessSkeletalMesh(SRenderView* renderView, CScene* scene, const SSkeletalMeshComponent* meshComponent, const bool doCulling, const SFrustum& viewFrustum, const SSceneLightCollection& /*sceneLights*/, const SEntity& editorRenderExemptEntity) const
	{
		const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(meshComponent);
		SMaterialComponent* materialComp = scene->GetComponent<SMaterialComponent>(meshComponent);

		if (!SComponent::IsValid(meshComponent) || !SComponent::IsValid(transformComp) || !SComponent::IsValid(materialComp))
			return;

		SSkeletalMeshAsset* asset = AssetRegistry->RequestAssetData<SSkeletalMeshAsset>(meshComponent->AssetReference, meshComponent->Owner.GUID);
		if (asset == nullptr)
			return;

		const bool deferCommand = meshComponent->Owner == editorRenderExemptEntity;
		U32 drawID = meshComponent->AssetReference.UID + UComponentAlgo::CalculateAggregateMaterialID(materialComp);
		if (deferCommand)
			drawID = CRenderManager::SkipEditorRenderDrawID;

		// TODO.NW: Consider making a utility function along the lines of GetBoundingSphere(asset, transformMatrix);
		const SMatrix& transformMatrix = transformComp->Transform.GetMatrix();
		// NW: This seems to give the right results, notice the Hadamard multiplication between bounds vector and scale
		const F32 radius = ((asset->BoundsMax - asset->BoundsMin) * transformMatrix.GetScale()).Size();
		const SSphere meshBoundingSphere = SSphere((SVector4(asset->BoundsCenter, 1.0f) * transformMatrix).ToVector3(), radius);

		// TODO.NW: Figure out where to put this
		if (materialComp->AssetReferences.size() != asset->NumberOfMaterials)
			materialComp->AssetReferences.resize(asset->NumberOfMaterials, SAssetReference("Resources/M_MeshPreview.hva"));

		std::vector<SGraphicsMaterialAsset*> materialAssets = AssetRegistry->RequestAssetData<SGraphicsMaterialAsset>(materialComp->AssetReferences, materialComp->Owner.GUID);

		// TODO.NW: It's probably a great idea to save this in the runtime asset for use here, like the draw call data is now,
		// if we can handle the transition in the render resource registry nicely. Might be a thing to keep buffers loaded
		// in the registry itself while the asset is loaded? Maybe.
		// When do we fill the material data?
		std::vector<SPrimitiveData> primitiveDataOnly;
		std::vector<SMeshDrawData> fullDrawData;

		for (const SDrawCallData& drawCallData : asset->DrawCallData)
		{
			SPrimitiveData primitiveData;
			primitiveData.VertexBufferHandle = renderView->RenderResourceRegistry->DeclareVertexBuffer<SSkeletalMeshVertex>(&RenderManager->GetRenderStateManager().VertexBuffers[drawCallData.VertexBufferIndex], renderView->RenderViewID);
			primitiveData.IndexBufferHandle = renderView->RenderResourceRegistry->DeclareIndexBuffer(&RenderManager->GetRenderStateManager().IndexBuffers[drawCallData.IndexBufferIndex], renderView->RenderViewID);
			primitiveData.IndexCount = drawCallData.IndexCount;
			primitiveDataOnly.push_back(primitiveData);

			const SEngineGraphicsMaterial& material = materialAssets[drawCallData.MaterialIndex]->Material;

			SMeshDrawData meshDrawData;
			meshDrawData.PrimitiveData = primitiveData;
			std::tie(meshDrawData.MaterialTextureHandles, meshDrawData.MaterialBufferData) = ProcessMaterialData(renderView, material, materialComp->Owner.GUID);
			fullDrawData.push_back(meshDrawData);
		}

		// TODO.NW: Implement skel mesh shadow casting
		/*for (U64 i = 0; i < sceneLights.DirectionalLights.size(); i++)
		{
			if (!doCulling || sceneLights.DirectionalLightCullGeometry[i].Intersects(meshBoundingSphere))
			{
				std::unordered_map<U32, SSkeletalShadowCasterData>& shadowCasterData = renderView->DirectionalLightDrawData[i].ShadowCasterData;
				if (!shadowCasterData.contains(meshComponent->AssetReference.UID))
					shadowCasterData.emplace(meshComponent->AssetReference.UID, SSkeletalShadowCasterData{ .PrimitiveData = primitiveDataOnly, .Transforms = {} });

				shadowCasterData.at(meshComponent->AssetReference.UID).Transforms.push_back(transformMatrix);
			}
		}

		for (U64 i = 0; i < sceneLights.PointLights.size(); i++)
		{
			if (!doCulling || sceneLights.PointLightCullGeometry[i].Intersects(meshBoundingSphere))
			{
				std::unordered_map<U32, SSkeletalShadowCasterData>& shadowCasterData = renderView->PointLightDrawData[i].ShadowCasterData;
				if (!shadowCasterData.contains(meshComponent->AssetReference.UID))
					shadowCasterData.emplace(meshComponent->AssetReference.UID, SSkeletalShadowCasterData{ .PrimitiveData = primitiveDataOnly, .Transforms = {} });

				shadowCasterData.at(meshComponent->AssetReference.UID).Transforms.push_back(transformMatrix);
			}
		}

		for (U64 i = 0; i < sceneLights.Spotlights.size(); i++)
		{
			if (!doCulling || sceneLights.SpotlightCullGeometry[i].Intersects(meshBoundingSphere))
			{
				std::unordered_map<U32, SSkeletalShadowCasterData>& shadowCasterData = renderView->SpotlightDrawData[i].ShadowCasterData;
				if (!shadowCasterData.contains(meshComponent->AssetReference.UID))
					shadowCasterData.emplace(meshComponent->AssetReference.UID, SSkeletalShadowCasterData{ .PrimitiveData = primitiveDataOnly, .Transforms = {} });

				shadowCasterData.at(meshComponent->AssetReference.UID).Transforms.push_back(transformMatrix);
			}
		}*/

		if (doCulling && !viewFrustum.Intersects(meshBoundingSphere))
			return;

		if (!renderView->DrawData.SkeletalMeshDrawData.contains(drawID))
			renderView->DrawData.SkeletalMeshDrawData.emplace(drawID, SSkeletalMeshDrawData{ .DrawData = fullDrawData, .Transforms = {}, .Entities = {}, .Bones = std::vector<SMatrix>(asset->BindPoseBones.size(), SMatrix::Identity) });

		SSkeletalMeshDrawData& drawData = renderView->DrawData.SkeletalMeshDrawData.at(drawID);
		drawData.Transforms.push_back(transformMatrix);
		drawData.Entities.push_back(meshComponent->Owner);
		
		// TODO.NW: Still need to instance skel meshes somehow
		const SSkeletalAnimationComponent* animationComponent = scene->GetComponent<SSkeletalAnimationComponent>(meshComponent);
		if (SComponent::IsValid(animationComponent))
			drawData.Bones = animationComponent->Bones;
	}

	void CRenderSystem::ProcessDecal(SRenderView* renderView, CScene* scene, const SDecalComponent* component, const bool doCulling, const SFrustum& viewFrustum) const
	{
		const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(component);

		if (!SComponent::IsValid(component) || !SComponent::IsValid(transformComp))
			return;

		SGraphicsMaterialAsset* asset = AssetRegistry->RequestAssetData<SGraphicsMaterialAsset>(component->AssetReference, component->Owner.GUID);
		if (asset == nullptr)
			return;

		const U32 drawID = component->AssetReference.UID;
		
		// NW: These are assumed correct from the form of GeometryPrimitives::DecalProjector
		const SVector projectorObjectMin = SVector(-0.5f);
		const SVector projectorObjectMax = SVector(0.5f);
		const SVector projectorObjectCenter = SVector::Zero;

		const SMatrix& transformMatrix = transformComp->Transform.GetMatrix();
		// NW: This seems to give the right results, notice the Hadamard multiplication between bounds vector and scale
		const F32 radius = ((projectorObjectMax - projectorObjectMin) * transformMatrix.GetScale()).Size();
		const SSphere meshBoundingSphere = SSphere((SVector4(projectorObjectCenter, 1.0f) * transformMatrix).ToVector3(), radius);

		if (doCulling && !viewFrustum.Intersects(meshBoundingSphere))
			return;

		if (!renderView->DrawData.DecalDrawData.contains(drawID))
		{
			SDecalDrawData decalDrawData;
			std::tie(decalDrawData.MaterialTextureHandles, decalDrawData.MaterialBufferData) = ProcessMaterialData(renderView, asset->Material, component->Owner.GUID);
			renderView->DrawData.DecalDrawData.emplace(drawID, decalDrawData);
		}

		SDecalDrawData& drawData = renderView->DrawData.DecalDrawData.at(drawID);
		drawData.Transforms.push_back(transformMatrix);
	}

	void CRenderSystem::ProcessSprite(SRenderView* renderView, CScene* scene, const SSpriteComponent* component, const bool doCulling, const SFrustum& viewFrustum) const
	{
		if (!SComponent::IsValid(component))
			return;

		STextureAsset* asset = AssetRegistry->RequestAssetData<STextureAsset>(component->AssetReference, component->Owner.GUID);
		if (asset == nullptr)
			return;

		const U32 drawID = component->AssetReference.UID;

		const STransformComponent* transformComp = scene->GetComponent<STransformComponent>(component);
		const STransform2DComponent* transform2DComp = scene->GetComponent<STransform2DComponent>(component);
		if (SComponent::IsValid(transformComp))
		{
			if (doCulling)
			{
				// NW: These are assumed correct from the form of GeometryPrimitives::SpriteQuad
				const SVector quadObjectMin = SVector(-0.5f, -0.5f, 0.0f);
				const SVector quadObjectMax = SVector(0.5f, 0.5f, 0.0f);
				const SVector quadObjectCenter = SVector::Zero;

				const SMatrix& transformMatrix = transformComp->Transform.GetMatrix();
				// NW: This seems to give the right results, notice the Hadamard multiplication between bounds vector and scale
				const F32 radius = ((quadObjectMax - quadObjectMin) * transformMatrix.GetScale()).Size();
				const SSphere quadBoundingSphere = SSphere((SVector4(quadObjectCenter, 1.0f) * transformMatrix).ToVector3(), radius);

				if (!viewFrustum.Intersects(quadBoundingSphere))
					return;
			}

			if (!renderView->DrawData.WorldSpaceSpriteDrawData.contains(drawID))
			{
				SRenderResourceHandle spriteTextureHandle = renderView->RenderResourceRegistry->DeclareRenderTexture(&asset->RenderTexture, renderView->RenderViewID);
				renderView->DrawData.WorldSpaceSpriteDrawData.emplace(drawID, SSpriteDrawData{ .SpriteTextureHandle = spriteTextureHandle });
			}

			SSpriteDrawData& spriteDrawData = renderView->DrawData.WorldSpaceSpriteDrawData.at(drawID);
			spriteDrawData.Transforms.push_back(transformComp->Transform.GetMatrix());
			spriteDrawData.UVRects.push_back(component->UVRect);
			spriteDrawData.Colors.emplace_back(component->Color.AsVector4());
			spriteDrawData.Entities.push_back(component->Owner);
		}
		else if (SComponent::IsValid(transform2DComp))
		{
			if (doCulling)
			{
				// TODO.NW: Figure out bounding quad for rotated screen space quad, check intersection with screen quad
				// (or just directly check transformed (including aspect ratio) vertices against -0.5 -> 0.5 space)
			}

			if (!renderView->DrawData.ScreenSpaceSpriteDrawData.contains(drawID))
			{
				// TODO.NW: Need unique names for all external assets that are declared, maybe if they are external they
				// can just use the asset ref ID as resource ID?
				SRenderResourceHandle spriteTextureHandle = renderView->RenderResourceRegistry->DeclareRenderTexture(&asset->RenderTexture, renderView->RenderViewID);
				renderView->DrawData.ScreenSpaceSpriteDrawData.emplace(drawID, SSpriteDrawData{ .SpriteTextureHandle = spriteTextureHandle });
			}

			SMatrix screenSpaceMatrix;
			screenSpaceMatrix.SetScale(transform2DComp->Scale.X, transform2DComp->Scale.Y, 1.0f);
			screenSpaceMatrix *= SMatrix::CreateRotationAroundZ(UMath::DegToRad(transform2DComp->DegreesRoll));
			screenSpaceMatrix.SetTranslation({ transform2DComp->Position.X, transform2DComp->Position.Y, 0.0f });

			SSpriteDrawData& spriteDrawData = renderView->DrawData.ScreenSpaceSpriteDrawData.at(drawID);
			spriteDrawData.Transforms.push_back(screenSpaceMatrix);
			spriteDrawData.UVRects.push_back(component->UVRect);
			spriteDrawData.Colors.emplace_back(component->Color.AsVector4());
			spriteDrawData.Entities.push_back(component->Owner);
		}
	}

	void CRenderSystem::ProcessUICanvas(SRenderView* renderView, CScene* scene, const SUICanvasComponent* component) const
	{
		if (!SComponent::IsValid(component) || !component->IsActive)
			return;

		const STransform2DComponent* transform2DComp = scene->GetComponent<STransform2DComponent>(component);
		if (!SComponent::IsValid(transform2DComp))
			return;
		
		for (const SUIElement& element : component->Elements)
		{
			if (element.StateAssetReferences.size() != STATIC_U64(EUIElementState::Count))
				continue;

			if (element.UVRects.size() != STATIC_U64(EUIElementState::Count))
				continue;

			const SAssetReference& assetReference = element.StateAssetReferences[STATIC_U8(element.State)];
			if (!assetReference.IsValid())
				continue;

			STextureAsset* asset = AssetRegistry->RequestAssetData<STextureAsset>(assetReference, component->Owner.GUID);
			if (asset == nullptr)
				continue;

			const U32 drawID = assetReference.UID;

			if (!renderView->DrawData.ScreenSpaceSpriteDrawData.contains(drawID))
			{
				// TODO.NW: Need unique names for all external assets that are declared, maybe if they are external they
				// can just use the asset ref ID as resource ID?
				SRenderResourceHandle spriteTextureHandle = renderView->RenderResourceRegistry->DeclareRenderTexture(&asset->RenderTexture, renderView->RenderViewID);
				renderView->DrawData.ScreenSpaceSpriteDrawData.emplace(drawID, SSpriteDrawData{ .SpriteTextureHandle = spriteTextureHandle });
			}

			SMatrix screenSpaceMatrix;
			screenSpaceMatrix.SetScale(transform2DComp->Scale.X * element.LocalScale.X, transform2DComp->Scale.Y * element.LocalScale.Y, 1.0f);
			screenSpaceMatrix *= SMatrix::CreateRotationAroundZ(UMath::DegToRad(transform2DComp->DegreesRoll + element.LocalDegreesRoll));
			screenSpaceMatrix.SetTranslation({ transform2DComp->Position.X + element.LocalPosition.X, transform2DComp->Position.Y + element.LocalPosition.Y, 0.0f });

			SSpriteDrawData& spriteDrawData = renderView->DrawData.ScreenSpaceSpriteDrawData.at(drawID);
			spriteDrawData.Transforms.push_back(screenSpaceMatrix);
			spriteDrawData.UVRects.push_back(element.UVRects[STATIC_U8(element.State)]);
			spriteDrawData.Colors.emplace_back(element.Color.AsVector4());
			spriteDrawData.Entities.push_back(component->Owner);			
		}	
	}

	SVolumetricLightBufferData CRenderSystem::ProcessVolumetricLightData(const SVolumetricLightComponent* component) const
	{
		const bool hasActiveVolumetricLightComp = SComponent::IsValid(component) && component->IsActive;

		return !hasActiveVolumetricLightComp ? SVolumetricLightBufferData{} :
			SVolumetricLightBufferData
			{
			.NumberOfSamplesReciprocal = 1.0f / component->NumberOfSamples,
			.LightPower = component->LightPower,
			.ScatteringProbability = component->ScatteringProbability,
			.HenyeyGreensteinGValue = component->HenyeyGreensteinGValue
			};
	}

	SShadowmapProcessingResult CRenderSystem::ProcessShadowmapBufferData(const std::vector<SShadowmapViewData>& viewData, const SVector2<F32>& shadowAtlasResolution, const F32 shadowTestTolerance) const
	{
		std::vector<SShadowmapBufferData> bufferData;
		std::vector<U16> viewportIndices;

		for (const SShadowmapViewData& data : viewData)
		{
			const CRenderViewport shadowmapViewport = StateManager->Viewports[data.ShadowmapViewportIndex];
			const SVector2<F32> shadowmapStartingUV = { shadowmapViewport.TopLeftX / shadowAtlasResolution.X, shadowmapViewport.TopLeftY / shadowAtlasResolution.Y };

			bufferData.emplace_back(SShadowmapBufferData
				{
				.ToShadowmapView = data.ShadowViewMatrix,
				.ToShadowmapProjection = data.ShadowProjectionMatrix,
				.ShadowmapPosition = data.ShadowPosition,
				.ShadowmapResolution = shadowmapViewport.GetResolution(),
				.ShadowAtlasResolution = shadowAtlasResolution,
				.ShadowmapStartingUV = shadowmapStartingUV,
				.ShadowTestTolerance = shadowTestTolerance
				});

			viewportIndices.push_back(data.ShadowmapViewportIndex);
		}

		return { bufferData, viewportIndices };
	}

	SStaticMeshDrawData* CRenderSystem::ProcessStaticGeometry(SRenderView* renderView, const std::vector<SDrawCallData>& drawCallData, const std::vector<SGraphicsMaterialAsset*>& materialAssets, const SSceneLightCollection& sceneLights, const bool doCulling, const SSphere& boundingSphere, const SFrustum& viewFrustum, const SMatrix& meshTransformMatrix, const U32 drawID, const U32 meshAssetID, const U64 assetRequester) const
	{
		// TODO.NW: It's probably a great idea to save this in the runtime asset for use here, like the draw call data is now,
		// if we can handle the transition in the render resource registry nicely. Might be a thing to keep buffers loaded
		// in the registry itself while the asset is loaded? Maybe.
		// When do we fill the material data?
		std::vector<SPrimitiveData> primitiveDataOnly;
		std::vector<SMeshDrawData> fullDrawData;

		for (const SDrawCallData& data : drawCallData)
		{
			SPrimitiveData primitiveData;
			primitiveData.VertexBufferHandle = renderView->RenderResourceRegistry->DeclareVertexBuffer<SStaticMeshVertex>(&RenderManager->GetRenderStateManager().VertexBuffers[data.VertexBufferIndex], renderView->RenderViewID);
			primitiveData.IndexBufferHandle = renderView->RenderResourceRegistry->DeclareIndexBuffer(&RenderManager->GetRenderStateManager().IndexBuffers[data.IndexBufferIndex], renderView->RenderViewID);
			primitiveData.IndexCount = data.IndexCount;
			primitiveDataOnly.push_back(primitiveData);

			const SEngineGraphicsMaterial& material = materialAssets[data.MaterialIndex]->Material;

			SMeshDrawData meshDrawData;
			meshDrawData.PrimitiveData = primitiveData;
			std::tie(meshDrawData.MaterialTextureHandles, meshDrawData.MaterialBufferData) = ProcessMaterialData(renderView, material, assetRequester);
			fullDrawData.push_back(meshDrawData);
		}

		for (U64 i = 0; i < sceneLights.DirectionalLights.size(); i++)
		{
			if (!doCulling || sceneLights.DirectionalLightCullGeometry[i].Intersects(boundingSphere))
			{
				std::unordered_map<U32, SStaticShadowCasterData>& shadowCasterData = renderView->DrawData.DirectionalLightDrawData[i].ShadowCasterData;
				if (!shadowCasterData.contains(meshAssetID))
					shadowCasterData.emplace(meshAssetID, SStaticShadowCasterData{ .PrimitiveData = primitiveDataOnly, .Transforms = {} });

				shadowCasterData.at(meshAssetID).Transforms.push_back(meshTransformMatrix);
			}
		}

		for (U64 i = 0; i < sceneLights.PointLights.size(); i++)
		{
			if (!doCulling || sceneLights.PointLightCullGeometry[i].Intersects(boundingSphere))
			{
				std::unordered_map<U32, SStaticShadowCasterData>& shadowCasterData = renderView->DrawData.PointLightDrawData[i].ShadowCasterData;
				if (!shadowCasterData.contains(meshAssetID))
					shadowCasterData.emplace(meshAssetID, SStaticShadowCasterData{ .PrimitiveData = primitiveDataOnly, .Transforms = {} });

				shadowCasterData.at(meshAssetID).Transforms.push_back(meshTransformMatrix);
			}
		}

		for (U64 i = 0; i < sceneLights.Spotlights.size(); i++)
		{
			if (!doCulling || sceneLights.SpotlightCullGeometry[i].Intersects(boundingSphere))
			{
				std::unordered_map<U32, SStaticShadowCasterData>& shadowCasterData = renderView->DrawData.SpotlightDrawData[i].ShadowCasterData;
				if (!shadowCasterData.contains(meshAssetID))
					shadowCasterData.emplace(meshAssetID, SStaticShadowCasterData{ .PrimitiveData = primitiveDataOnly, .Transforms = {} });

				shadowCasterData.at(meshAssetID).Transforms.push_back(meshTransformMatrix);
			}
		}

		if (doCulling && !viewFrustum.Intersects(boundingSphere))
			return nullptr;

		if (!renderView->DrawData.StaticMeshDrawData.contains(drawID))
			renderView->DrawData.StaticMeshDrawData.emplace(drawID, SStaticMeshDrawData{ .DrawData = fullDrawData, .Transforms = {}, .Entities = {} });

		return &renderView->DrawData.StaticMeshDrawData.at(drawID);
	}

	SMaterialProcessingResult CRenderSystem::ProcessMaterialData(SRenderView* renderView, const SEngineGraphicsMaterial& material, const U64 assetRequester) const
	{
		// TODO.NW: Potentially finish building these (assigning material resources) after light binding and camera frustum culling?
		std::map<U32, CStaticRenderTexture> uniqueMaterialTextures = material.GetRenderTextures(assetRequester);

		std::vector<SRenderResourceHandle> textureHandles;
		for (auto& [textureUID, texture] : uniqueMaterialTextures)
		{
			textureHandles.push_back(renderView->RenderResourceRegistry->DeclareRenderTexture(&texture, renderView->RenderViewID));
		}

		// Post Processing material buffer: Assigning runtime index from unique texture set
		SMaterialBufferData bufferData = SMaterialBufferData(material);
		for (SRuntimeGraphicsMaterialProperty& property : bufferData.Properties)
		{
			auto it = uniqueMaterialTextures.find(property.TextureUID);
			if (it == uniqueMaterialTextures.end())
				continue;

			property.TextureIndex = STATIC_F32(std::distance(uniqueMaterialTextures.begin(), it));
		}

		return std::tuple(textureHandles, bufferData);
	}

	void CRenderSystem::FreezeRendering(const SInputActionPayload payload)
	{
		if (payload.Event != EInputActionEvent::FreezeRendering)
			return;

		// TODO.NW: Should actually freeze rendering so you can accurately debug culling and so on
		IsUpdatingDebugFrustum = !IsUpdatingDebugFrustum;
	}
}
