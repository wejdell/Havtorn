// Copyright 2022 Team Havtorn. All Rights Reserved.

#include "Includes/FullscreenShaderStructs.hlsli"

PixelOutput main(VertexToPixel input) {
	PixelOutput returnValue;
	const float3 resource = fullscreenTexture1.Sample(defaultSampler, input.UV.xy).rgb;
	
	// NW: NOTE that this shader isn't and shouldn't be used with the HDR pipeline. It's not needed
	// (as the hdr pixels values can just be blurred directly) and will only blow out the highlights if applied.
	// It might still have some use for a non-HDR pipeline or at the very least as reference, which is why it's left here.
	
	//Snippet 1
	{
		const float luminance = dot(resource, float3(0.2126f, 0.7152f, 0.0722f));
        returnValue.Color.rgb = resource * pow(luminance, 5);
    }
	//Snippet 1
	
	//Snippet 2
	//{
	//	float luminance = dot(resource, float3(0.2126f, 0.7152f, 0.0722f));
	//	float cutoff = 0.8f;
		
	//	if (luminance >= cutoff) {
	//		returnValue.myColor.rgb = resource;
	//	} else {
	//		returnValue.myColor.rgb = float3(0.0f, 0.0f, 0.0f);
	//	}
	//}
	//Snippet 2
	
	//Snippet 3
	//{
 //       float luminance = dot(resource, float3(0.2126f, 0.7152f, 0.0722f));
 //       float cutoff = 0.5f;
 //       luminance = saturate(luminance - cutoff);
 //       returnValue.myColor.rgb = resource * luminance * (1.0f / cutoff);
 //   }
	//Snippet 3
	
	//Snippet 4
	//{
 //       float luminance = dot(resource, float3(0.2126f, 0.7152f, 0.0722f));
 //       float cutoff = 0.8f;
 //       if (luminance >= cutoff)
 //       {
 //           returnValue.myColor.rgb = resource;
 //       }
 //       else if (luminance >= cutoff * 0.5f)
 //       {
 //           float fade = luminance / cutoff;
 //           fade = pow(fade, 5);
 //           returnValue.myColor.rgb = resource * fade;
 //       }
 //       else
 //       {
 //           returnValue.myColor.rgb = float3(0.0f, 0.0f, 0.0f);
 //       }
 //   }
	//Snippet 4
	
	returnValue.Color.a = 1.0f;
	return returnValue;
};