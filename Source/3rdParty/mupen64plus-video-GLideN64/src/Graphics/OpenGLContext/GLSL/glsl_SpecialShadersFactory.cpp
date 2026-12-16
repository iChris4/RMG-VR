#include <assert.h>
#include <N64.h>
#include <FrameBuffer.h>
#include <gDP.h>
#include <GBI.h>
#include <Config.h>
#include <PaletteTexture.h>
#include <ZlutTexture.h>
#include <Graphics/Parameters.h>
#include <Graphics/ObjectHandle.h>
#include <Graphics/ShaderProgram.h>
#include <Graphics/OpenGLContext/opengl_CachedFunctions.h>
#include <Config.h>
#include "glsl_SpecialShadersFactory.h"
#include "glsl_ShaderPart.h"
#include "glsl_FXAA.h"
#include "glsl_Utils.h"

namespace glsl {

	/*---------------VertexShaderPart-------------*/

	class VertexShaderRectNocolor : public ShaderPart
	{
	public:
		VertexShaderRectNocolor(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"IN highp vec4 aRectPosition;									\n"
				"void main()                                                    \n"
				"{                                                              \n"
				"  gl_Position = aRectPosition;									\n"
				"  gl_Position.xy += uVertexOffset * vec2(gl_Position.w);		\n"
				"  gl_Position.xy -= vec2(0.5*screenSizeDims) * gl_Position.ww;	\n"
				"  gl_Position.xy /= vec2(0.5*screenSizeDims);					\n"
				"}                                                              \n"
				;
		}
	};

	class VertexShaderTexturedRect : public ShaderPart
	{
	public:
		VertexShaderTexturedRect(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"IN highp vec4 aRectPosition;	\n"
				"IN highp vec2 aTexCoord0;		\n"
				"OUT mediump vec2 vTexCoord0;	\n"
				"void main()					\n"
				"{								\n"
				"  gl_Position = aRectPosition;	\n"
				"  vTexCoord0 = aTexCoord0;		\n"
				"}								\n"
			;
		}
	};

	/*---------------ShadowMapShaderPart-------------*/

	class ShadowMapFragmentShader : public ShaderPart
	{
	public:
		ShadowMapFragmentShader(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"uniform lowp usampler2D uZlutImage;\n"
				"uniform lowp usampler2D uTlutImage;\n"
				"uniform sampler2D uDepthImage;		\n"
				"uniform lowp vec4 uFogColor;								\n"
				;

			if (config.frameBufferEmulation.N64DepthCompare != Config::dcDisable) {
				if (_glinfo.imageTextures && !_glinfo.n64DepthWithFbFetch)
					m_part += "layout(binding = 2, r32f) highp uniform restrict readonly image2D uDepthImageZ;		\n";

				if (_glinfo.n64DepthWithFbFetch) {
					m_part +=
						"layout(location = 0) OUT lowp vec4 fragColor;	\n"
						"layout(location = 1) inout highp vec4 depthZ;	\n"
						;
				} else
					m_part += "OUT lowp vec4 fragColor;									\n";
			} else
				m_part += "OUT lowp vec4 fragColor;	\n";

			m_part +=
				"lowp float get_alpha()										\n"
				"{															\n"
				;

			if (config.frameBufferEmulation.N64DepthCompare == Config::dcDisable) {
				if (_glinfo.fetch_depth) {
					m_part +=
						"  highp float bufZ = gl_LastFragDepthARM;	\n"
						;
				} else {
					m_part +=
						"  mediump ivec2 coord = ivec2(gl_FragCoord.xy);	\n"
						"  highp float bufZ = texelFetch(uDepthImage,coord, 0).r;	\n"
						;
				}
			} else {
				// Either _glinfo.imageTextures or _glinfo.ext_fetch must be enabled when N64DepthCompare != 0
				// see GLInfo::init()
				if (_glinfo.n64DepthWithFbFetch) {
					m_part +=
						"  highp float bufZ = depthZ.r;	\n"
						;
				} else if (_glinfo.imageTextures) {
					m_part +=
						"  mediump ivec2 coord = ivec2(gl_FragCoord.xy);	\n"
						"  highp float bufZ = imageLoad(uDepthImageZ,coord).r;	\n"
						;
				}
			}

			m_part +=
				"  highp int iZ = bufZ > 0.999 ? 262143 : int(floor(bufZ * 262143.0));\n"
				"  mediump int y0 = clamp(iZ/512, 0, 511);					\n"
				"  mediump int x0 = iZ - 512*y0;							\n"
				"  highp uint iN64z = texelFetch(uZlutImage,ivec2(x0,y0), 0).r;		\n"
				"  highp float n64z = clamp(float(iN64z)/65532.0, 0.0, 1.0);\n"
				"  highp int index = min(255, int(n64z*255.0));				\n"
				"  highp uint iAlpha = texelFetch(uTlutImage,ivec2(index,0), 0).r;\n"
				"  return float(iAlpha>>8)/255.0;							\n"
				"}															\n"
				"void main()												\n"
				"{															\n"
				"  fragColor = vec4(uFogColor.rgb, get_alpha());			\n"
				"}															\n"
				;
		}
	};

	/*---------------TexrectDrawerShaderPart-------------*/

	class TexrectDrawerTex3PointFilter : public ShaderPart
	{
	public:
		TexrectDrawerTex3PointFilter(const opengl::GLInfo & _glinfo)
		{
			if (_glinfo.isGLES2) {
				m_part =
					"#if (__VERSION__ > 120)																						\n"
					"# define IN in																									\n"
					"# define OUT out																								\n"
					"#else																											\n"
					"# define IN varying																							\n"
					"# define OUT																									\n"
					"#ifndef GL_FRAGMENT_PRECISION_HIGH																				\n"
					"# define highp mediump																							\n"
					"#endif																											\n"
					"#endif // __VERSION __																							\n"
					"lowp vec4 uTestColor = vec4(4.0/255.0, 2.0/255.0, 1.0/255.0, 0.0);												\n"
					"uniform lowp int uEnableAlphaTest;																				\n"
					"uniform mediump vec2 uTextureSize;																				\n"
					// 3 point texture filtering.
					// Original author: ArthurCarvalho
					// GLSL implementation: twinaphex, mupen64plus-libretro project.
					"#define TEX_OFFSET(off) texture2D(tex, texCoord - (off)/texSize)												\n"
					"lowp vec4 texFilter(in sampler2D tex, in mediump vec2 texCoord)												\n"
					"{																												\n"
					"  lowp vec4 c = texture2D(tex, texCoord);																		\n"
					"  if (c == uTestColor) discard;																				\n"
					"  if (uEnableAlphaTest != 0 && !(c.a > 0.0)) discard;															\n"
					"  mediump vec2 texSize = uTextureSize;																			\n"
					"																												\n"
					"  mediump vec2 offset = fract(texCoord*texSize - vec2(0.5));													\n"
					"  offset -= step(1.0, offset.x + offset.y);																	\n"
					"  lowp vec4 zero = vec4(0.0);					 																\n"
					"  lowp vec4 c0 = TEX_OFFSET(offset);																			\n"
					"  c0 = c * vec4(equal(c0, uTestColor)) + c0 * vec4(notEqual(c0, uTestColor));									\n"
					"  lowp vec4 c1 = TEX_OFFSET(vec2(offset.x - sign(offset.x), offset.y));										\n"
					"  c0 = c * vec4(equal(c1, uTestColor)) + c1 * vec4(notEqual(c1, uTestColor));									\n"
					"  lowp vec4 c2 = TEX_OFFSET(vec2(offset.x, offset.y - sign(offset.y)));										\n"
					"  c2 = c * vec4(equal(c2, uTestColor)) + c2 * vec4(notEqual(c2, uTestColor));									\n"
					"  return c0 + abs(offset.x)*(c1-c0) + abs(offset.y)*(c2-c0);													\n"
					"}																												\n"
					"																												\n"
				;
			} else {
				m_part =
					// 3 point texture filtering.
					// Original author: ArthurCarvalho
					// GLSL implementation: twinaphex, mupen64plus-libretro project.
					"#define TEX_OFFSET(off, tex, texCoord, texSize) texture(tex, texCoord - (off)/texSize)							\n"
					"#define TEX_FILTER(name, tex, texCoord)																		\\\n"
					"{																												\\\n"
					"  lowp vec4 c = texture(tex, texCoord);		 																\\\n"
					"  if (c == uTestColor) discard;																				\\\n"
					"  if (uEnableAlphaTest == 1 && !(c.a > 0.0)) discard;															\\\n"
					"  mediump vec2 texSize = vec2(textureSize(tex,0));																\\\n"
					"  mediump vec2 offset = fract(texCoord*texSize - vec2(0.5));													\\\n"
					"  offset -= step(1.0, offset.x + offset.y);																	\\\n"
					"  lowp vec4 zero = vec4(0.0);					 																\\\n"
					"  lowp vec4 c0 = TEX_OFFSET(offset, tex, texCoord, texSize);													\\\n"
					"  c0 = c * vec4(equal(c0, uTestColor)) + c0 * vec4(notEqual(c0, uTestColor));									\\\n"
					"  lowp vec4 c1 = TEX_OFFSET(vec2(offset.x - sign(offset.x), offset.y), tex, texCoord, texSize);				\\\n"
					"  c1 = c * vec4(equal(c1, uTestColor)) + c1 * vec4(notEqual(c1, uTestColor));									\\\n"
					"  lowp vec4 c2 = TEX_OFFSET(vec2(offset.x, offset.y - sign(offset.y)), tex, texCoord, texSize);				\\\n"
					"  c2 = c * vec4(equal(c2, uTestColor)) + c2 * vec4(notEqual(c2, uTestColor));									\\\n"
					"  name = c0 + abs(offset.x)*(c1-c0) + abs(offset.y)*(c2-c0);													\\\n"
					"}																												\\\n"
					"																											    \n"
					;
			}
		}
	};

	class TexrectDrawerTexBilinearFilter : public ShaderPart
	{
	public:
		TexrectDrawerTexBilinearFilter(const opengl::GLInfo & _glinfo)
		{
			if (_glinfo.isGLES2) {
				m_part =
					"#if (__VERSION__ > 120)																						\n"
					"# define IN in																									\n"
					"# define OUT out																								\n"
					"#else																											\n"
					"# define IN varying																							\n"
					"# define OUT																									\n"
					"#ifndef GL_FRAGMENT_PRECISION_HIGH																				\n"
					"# define highp mediump																							\n"
					"#endif																											\n"
					"#endif // __VERSION __																							\n"
					"lowp vec4 uTestColor = vec4(4.0/255.0, 2.0/255.0, 1.0/255.0, 0.0);												\n"
					"uniform lowp int uEnableAlphaTest;																				\n"
					"uniform mediump vec2 uTextureSize;																				\n"
					"#define TEX_OFFSET(off) texture2D(tex, texCoord - (off)/texSize)												\n"
					"lowp vec4 texFilter(in sampler2D tex, in mediump vec2 texCoord)												\n"
					"{																												\n"
					"  lowp vec4 c = texture2D(tex, texCoord);																		\n"
					"  if (c == uTestColor) discard;																				\n"
					"  if (uEnableAlphaTest != 0 && !(c.a > 0.0)) discard;															\n"
					"  mediump vec2 texSize = uTextureSize;																			\n"
					"																												\n"
					"  mediump vec2 offset = fract(texCoord*texSize - vec2(0.5));													\n"
					"  offset -= step(1.0, offset.x + offset.y);																	\n"
					"  lowp vec4 zero = vec4(0.0);																					\n"
					"																												\n"
					"  lowp vec4 p0q0 = TEX_OFFSET(offset);																			\n"
					"  p0q0 = c * vec4(equal(p0q0, uTestColor)) + p0q0 * vec4(notEqual(p0q0, uTestColor));							\n"
					"  lowp vec4 p1q0 = TEX_OFFSET(vec2(offset.x - sign(offset.x), offset.y));										\n"
					"  p1q0 = c * vec4(equal(p1q0, uTestColor)) + p1q0 * vec4(notEqual(p1q0, uTestColor));							\n"
					"																												\n"
					"  lowp vec4 p0q1 = TEX_OFFSET(vec2(offset.x, offset.y - sign(offset.y)));				                        \n"
					"  p0q1 = c * vec4(equal(p0q1, uTestColor)) + p0q1 * vec4(notEqual(p0q1, uTestColor));							\n"
					"  lowp vec4 p1q1 = TEX_OFFSET(vec2(offset.x - sign(offset.x), offset.y - sign(offset.y)));						\n"
					"  p1q1 = c * vec4(equal(p1q1, uTestColor)) + p1q1 * vec4(notEqual(p1q1, uTestColor));							\n"
					"																												\n"
					"  mediump vec2 interpolationFactor = abs(offset);																\n"
					"  lowp vec4 pInterp_q0 = mix( p0q0, p1q0, interpolationFactor.x ); // Interpolates top row in X direction.		\n"
					"  lowp vec4 pInterp_q1 = mix( p0q1, p1q1, interpolationFactor.x ); // Interpolates bottom row in X direction.	\n"
					"  return mix( pInterp_q0, pInterp_q1, interpolationFactor.y ); // Interpolate in Y direction.					\n"
					"}																												\n"
					;
			}
			else {
				m_part =
					"#define TEX_OFFSET(off, tex, texCoord, texSize) texture(tex, texCoord - (off)/texSize)							\n"
					"#define TEX_FILTER(name, tex, texCoord)																		\\\n"
					"{																												\\\n"
					"  lowp vec4 c = texture(tex, texCoord);																		\\\n"
					"  if (c == uTestColor) discard;																				\\\n"
					"  if (uEnableAlphaTest == 1 && !(c.a > 0.0)) discard;															\\\n"
					"  mediump vec2 texSize = vec2(textureSize(tex,0));																\\\n"
					"  mediump vec2 offset = fract(texCoord*texSize - vec2(0.5));													\\\n"
					"  offset -= step(1.0, offset.x + offset.y);																	\\\n"
					"  lowp vec4 zero = vec4(0.0);																					\\\n"
					"																												\\\n"
					"  lowp vec4 p0q0 = TEX_OFFSET(offset, tex, texCoord, texSize);													\\\n"
					"  p0q0 = c * vec4(equal(p0q0, uTestColor)) + p0q0 * vec4(notEqual(p0q0, uTestColor));							\\\n"
					"  lowp vec4 p1q0 = TEX_OFFSET(vec2(offset.x - sign(offset.x), offset.y), tex, texCoord, texSize);				\\\n"
					"  p1q0 = c * vec4(equal(p1q0, uTestColor)) + p1q0 * vec4(notEqual(p1q0, uTestColor));							\\\n"
					"																												\\\n"
					"  lowp vec4 p0q1 = TEX_OFFSET(vec2(offset.x, offset.y - sign(offset.y)), tex, texCoord, texSize);				\\\n"
					"  p0q1 = c * vec4(equal(p0q1, uTestColor)) + p0q1 * vec4(notEqual(p0q1, uTestColor));							\\\n"
					"  lowp vec4 p1q1 = TEX_OFFSET(vec2(offset.x - sign(offset.x), offset.y - sign(offset.y)), tex, texCoord, texSize);	\\\n"
					"  p1q1 = c * vec4(equal(p1q1, uTestColor)) + p1q1 * vec4(notEqual(p1q1, uTestColor));							\\\n"
					"																												\\\n"
					"  mediump vec2 interpolationFactor = abs(offset);																\\\n"
					"  lowp vec4 pInterp_q0 = mix( p0q0, p1q0, interpolationFactor.x ); 											\\\n" // Interpolates top row in X direction.
					"  lowp vec4 pInterp_q1 = mix( p0q1, p1q1, interpolationFactor.x ); 											\\\n" // Interpolates bottom row in X direction.
					"  name = mix( pInterp_q0, pInterp_q1, interpolationFactor.y ); 												\\\n" // Interpolate in Y direction.
					"}																												\\\n"
					"																												\n"
				;
			}
		}
	};

	class TexrectDrawerFragmentDraw : public ShaderPart
	{
	public:
		TexrectDrawerFragmentDraw(const opengl::GLInfo & _glinfo)
		{
			if (_glinfo.isGLES2) {
				m_part =
					"uniform sampler2D uTex0;													\n"
					"IN mediump vec2 vTexCoord0;												\n"
					"OUT lowp vec4 fragColor;													\n"
					"void main()																\n"
					"{																			\n"
					"  fragColor = texFilter(uTex0, vTexCoord0);								\n"
					"  gl_FragColor = fragColor;												\n"
					"}																			\n"
				;
			} else {
				m_part =
					"uniform sampler2D uTex0;													\n"
					"uniform lowp int uEnableAlphaTest;											\n"
					"uniform highp float uPrimDepth;											\n"
					"lowp vec4 uTestColor = vec4(4.0/255.0, 2.0/255.0, 1.0/255.0, 0.0);			\n"
					"in mediump vec2 vTexCoord0;												\n"
					"out lowp vec4 fragColor;													\n"
					"void main()																\n"
					"{																			\n"
					"  TEX_FILTER(fragColor, uTex0, vTexCoord0);								\n"
					;
				if (config.generalEmulation.enableFragmentDepthWrite != 0 &&
					config.frameBufferEmulation.N64DepthCompare == Config::dcDisable) {
					m_part +=
						"  gl_FragDepth = uPrimDepth;											\n"
						;
				}
				m_part +=
					"}																			\n"
				;
			}
		}
	};

	class TexrectDrawerFragmentClear : public ShaderPart
	{
	public:
		TexrectDrawerFragmentClear(const opengl::GLInfo & _glinfo)
		{
			if (_glinfo.isGLES2) {
				m_part =
					"lowp vec4 uTestColor = vec4(4.0/255.0, 2.0/255.0, 1.0/255.0, 0.0);	\n"
					"void main()														\n"
					"{																	\n"
					"  gl_FragColor = uTestColor;										\n"
					"}																	\n"
				;
			} else {
				m_part =
					"lowp vec4 uTestColor = vec4(4.0/255.0, 2.0/255.0, 1.0/255.0, 0.0);	\n"
					"out lowp vec4 fragColor;													\n"
					"void main()																\n"
					"{																			\n"
					"  fragColor = uTestColor;													\n"
					"}																			\n"
				;
			}
		}
	};

	/*---------------Hybrid texture filter-------------*/

	static
		std::string const& getHybridTextureFilter()
	{
		static std::string strFilter =
			"uniform sampler2D uTex0;                                                         \n"
			"                                                                                 \n"
			"ivec2 get_texture_size()                                                         \n"
			"{                                                                                \n"
			"    return textureSize(uTex0, 0);                                                \n"
			"}                                                                                \n"
			"                                                                                 \n"
			"mediump vec2 norm2denorm(mediump vec2 uv)                                        \n"
			"{                                                                                \n"
			"    return uv * vec2(get_texture_size()) - 0.5;                                  \n"
			"}                                                                                \n"
			"                                                                                 \n"
			"mediump vec2 denorm2norm(mediump vec2 denorm_uv)                                 \n"
			"{                                                                                \n"
			"    return (denorm_uv + 0.5) / vec2(get_texture_size());                         \n"
			"}                                                                                \n"
			"                                                                                 \n"
			"mediump vec4 hybridFilter(mediump vec2 uv)                                       \n"
			"{                                                                                \n"
			"    mediump vec2 denorm_uv = norm2denorm(uv);                                    \n"
			"    mediump vec2 low_corner = floor(denorm_uv);                                  \n"
			"    mediump vec2 ratio = denorm_uv - low_corner;                                 \n"
			"                                                                                 \n"
				/*
				* 'radius' is the distance from the edge where interpolation happens.
				* It's calculated based on  how big a fragment is in denormalized
				* texture coordinates.
				*
				* E.g.: If a texel maps to 5 fragments, then each fragment is
				* 1/5 texels big. So the smooth transition should be between one and
				* two fragments big, since there are enough fragments to show the full
				* color of the texel.
				*
				* If a fragment is larger than one texel, we don't care, we're already
				* sampling the wrong texels, and should be using mipmaps instead.
				*/

				// Here, fwidth() is used to estimte how much denorm_uv changes per fragment.
				// But we divide it by 2, since fwidth() is adding abs(dx) + abs(dy).
			"    mediump vec2 fragment_size  = fwidth(denorm_uv) / 2.0;                       \n"
			"                                                                                 \n"
			"    mediump float is_frag_gt1, radius;                                           \n"
				// Do nothing if fragment is greater than 1 texel
				// Don't make the transition more than one fragment (+/- 0.5 fragment)
			"    is_frag_gt1 = step(1.0, fragment_size.s);                                    \n"
			"    radius = min(fragment_size.s, 0.5);                                          \n"
			"    ratio.s = ratio.s * is_frag_gt1 + smoothstep(0.5 - radius,                   \n"
			"        0.5 + radius,	ratio.s) * (1.0 - is_frag_gt1);                           \n"
			"    is_frag_gt1 = step(1.0, fragment_size.t);                                    \n"
			"    radius = min(fragment_size.t, 0.5);                                          \n"
			"    ratio.t = ratio.t * is_frag_gt1 + smoothstep(0.5 - radius,                   \n"
			"        0.5 + radius,	ratio.t) * (1.0 - is_frag_gt1);                           \n"
			"                                                                                 \n"
				// now bump the coord to the texel using ratio
			"    mediump vec2 new_denorm_uv = low_corner + ratio;                             \n"
			"    mediump vec2 new_uv = denorm2norm(new_denorm_uv);                            \n"
			"    return texture2D(uTex0, new_uv);                                             \n"
			"}                                                                                \n"
			;
		return strFilter;
	}

	/*---------------TexrectCopyShaderPart-------------*/

	class TexrectUpscaleCopy : public ShaderPart
	{
	public:
		TexrectUpscaleCopy(const opengl::GLInfo & _glinfo)
		{
			if (config.generalEmulation.enableHybridFilter) {
				m_part = getHybridTextureFilter();
				m_part +=
					"IN mediump vec2 vTexCoord0;						\n"
					"OUT lowp vec4 fragColor;							\n"
					"													\n"
					"void main()										\n"
					"{													\n"
					"	fragColor = hybridFilter(vTexCoord0);	        \n"
					;
			} else {
				m_part =
					"IN mediump vec2 vTexCoord0;							\n"
					"uniform sampler2D uTex0;								\n"
					"OUT lowp vec4 fragColor;								\n"
					"														\n"
					"void main()											\n"
					"{														\n"
					"	fragColor = texture2D(uTex0, vTexCoord0);			\n"
					;
			}
		}
	};

	class TexrectDownscaleCopy : public ShaderPart
	{
	public:
		TexrectDownscaleCopy(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"IN mediump vec2 vTexCoord0;							\n"
				"uniform sampler2D uTex0;								\n"
				"OUT lowp vec4 fragColor;								\n"
				"														\n"
				"void main()											\n"
				"{														\n"
				"	fragColor = texture2D(uTex0, vTexCoord0);			\n"
				;
		}
	};

	/*---------------TexrectDepthCopyShaderPart-------------*/

	class TexrectColorAndDepthUpscaleCopy : public ShaderPart
	{
	public:
		TexrectColorAndDepthUpscaleCopy(const opengl::GLInfo & _glinfo)
		{
			if (config.generalEmulation.enableHybridFilter) {
				m_part = getHybridTextureFilter();
				m_part +=
					"IN mediump vec2 vTexCoord0;						\n"
					"uniform sampler2D uTex1;							\n"
					"OUT lowp vec4 fragColor;							\n"
					"													\n"
					"void main()										\n"
					"{													\n"
					"	fragColor = hybridFilter(vTexCoord0);	        \n"
					"	gl_FragDepth = texture2D(uTex1, vTexCoord0).r;	\n"
					;
			} else {
				m_part =
					"IN mediump vec2 vTexCoord0;							\n"
					"uniform sampler2D uTex0;								\n"
					"uniform sampler2D uTex1;								\n"
					"OUT lowp vec4 fragColor;								\n"
					"														\n"
					"void main()											\n"
					"{														\n"
					"	fragColor = texture2D(uTex0, vTexCoord0);			\n"
					"	gl_FragDepth = texture2D(uTex1, vTexCoord0).r;		\n"
					;
			}
		}
	};

	class TexrectColorAndDepthDownscaleCopy : public ShaderPart
	{
	public:
		TexrectColorAndDepthDownscaleCopy(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"IN mediump vec2 vTexCoord0;							\n"
				"uniform sampler2D uTex0;								\n"
				"uniform sampler2D uTex1;								\n"
				"OUT lowp vec4 fragColor;								\n"
				"														\n"
				"void main()											\n"
				"{														\n"
				"	fragColor = texture2D(uTex0, vTexCoord0);			\n"
				"	gl_FragDepth = texture2D(uTex1, vTexCoord0).r;		\n"
				;
		}
	};

	/*---------------PostProcessorShaderPart-------------*/

	class GammaCorrection : public ShaderPart
	{
	public:
		GammaCorrection(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"IN mediump vec2 vTexCoord0;													\n"
				"uniform sampler2D uTex0;													\n"
				"uniform lowp float uGammaCorrectionLevel;									\n"
				"OUT lowp vec4 fragColor;													\n"
				"void main()																\n"
				"{																			\n"
				"    fragColor = texture2D(uTex0, vTexCoord0);								\n"
				"    fragColor.rgb = pow(fragColor.rgb, vec3(1.0 / uGammaCorrectionLevel));	\n"
				;
		}
	};

	/*---------------TextDrawerShaderPart-------------*/

	class TextDraw : public ShaderPart
	{
	public:
		TextDraw(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"IN mediump vec2 vTexCoord0;	\n"
				"uniform sampler2D uTex0;			\n"
				"uniform lowp vec4 uColor;		\n"
				"OUT lowp vec4 fragColor;			\n"
				"															\n"
				"void main()																														\n"
				"{																																			\n"
				"  fragColor = pow(texture2D(uTex0, vTexCoord0).r, 1.0 / 1.8) * uColor;	\n"
			;
		}
	};

	/*---------------VRBackgroundShaderPart-------------*/

	// VR: the background as the game drew it in its picture (uTex0, mipmapped),
	// seen at infinity from an eye whose view fills the picture being drawn:
	// each pixel's direction in the game camera's frame (uEye), its tangents,
	// and back to the game's picture (uProject). Outside the background's
	// window: black, its mean colour, its edges drawn out, or a dome that
	// continues its rows (see graphics::VRBackgroundParameters). Tile (mode 4):
	// a picture that repeats (a tiled texture) all around, every direction by
	// its angles from the camera's axis, wrapped into one period of the picture.
	class VRBackgroundFragment : public ShaderPart
	{
	public:
		VRBackgroundFragment(const opengl::GLInfo & _glinfo)
		{
			m_part =
				"IN mediump vec2 vTexCoord0;												\n"
				"uniform sampler2D uTex0;													\n"
				"uniform highp vec2 uTexSize;												\n"
				"uniform highp vec3 uEye[3];													\n"
				"uniform highp vec4 uProject;												\n"
				"uniform highp vec4 uTangents;												\n"
				"uniform highp vec4 uWindow;												\n"
				"uniform lowp int uMode;													\n"
				"uniform highp float uLod;													\n"
				"uniform highp vec4 uTile;													\n"
				"OUT lowp vec4 fragColor;													\n"
				"highp vec2 vrUV(highp vec2 t)												\n"
				"{																			\n"
				"  return vec2(t.x * uProject.x + uProject.y, t.y * uProject.z + uProject.w) / uTexSize;	\n"
				"}																			\n"
				"lowp vec3 vrRowMean(highp float y)											\n"
				"{																			\n"
				"  highp float hw = min(0.0625 * (uWindow.z - uWindow.x), 0.5 * (uWindow.w - uWindow.y));\n"
				"  y = clamp(y, uWindow.y + hw, uWindow.w - hw);\n"
				"  lowp vec3 sum = vec3(0.0);												\n"
				"  for (int i = 0; i < 8; ++i) {											\n"
				"    highp float x = mix(uWindow.x, uWindow.z, (float(i) + 0.5) / 8.0);		\n"
				"    sum += textureLod(uTex0, vec2(x, y) / uTexSize, max(uLod - 1.0, 0.0)).rgb;				\n"
				"  }																		\n"
				"  return sum * 0.125;														\n"
				"}																			\n"
				"lowp vec3 vrMean()															\n"
				"{																			\n"
				"  lowp vec3 sum = vec3(0.0);												\n"
				"  for (int i = 0; i < 4; ++i) {											\n"
				"    for (int j = 0; j < 4; ++j) {											\n"
				"      highp vec2 p = mix(uWindow.xy, uWindow.zw, (vec2(float(i), float(j)) + 0.5) / 4.0);	\n"
				"      sum += textureLod(uTex0, p / uTexSize, uLod).rgb;					\n"
				"    }																		\n"
				"  }																		\n"
				"  return sum / 16.0;														\n"
				"}																			\n"
				"lowp vec3 vrTile(highp vec3 d)												\n"
				"{																			\n"
				"  highp float yaw = atan(d.x, -d.z);										\n"
				"  highp float pitch = atan(d.y, length(d.xz));								\n"
				"  highp vec2 p = vec2(yaw * uTile.z + uProject.y, pitch * uTile.w + uProject.w);	\n"
				// The steps between pixels, without the turn yaw jumps behind
				"  highp vec2 dyaw = vec2(dFdx(yaw), dFdy(yaw));							\n"
				"  dyaw -= 6.2831853 * floor(dyaw / 6.2831853 + 0.5);						\n"
				"  highp vec2 dpitch = vec2(dFdx(pitch), dFdy(pitch));						\n"
				"  highp vec2 pdx = vec2(dyaw.x * uTile.z, dpitch.x * uTile.w);			\n"
				"  highp vec2 pdy = vec2(dyaw.y * uTile.z, dpitch.y * uTile.w);			\n"
				// One period in the middle of the window; with none down, the window's rows
				"  highp vec2 mid = 0.5 * (uWindow.xy + uWindow.zw);						\n"
				"  highp vec2 size = uWindow.zw - uWindow.xy;								\n"
				"  highp vec2 q;															\n"
				"  highp float base = mid.x - 0.5 * uTile.x;								\n"
				"  q.x = base + mod(p.x - base, uTile.x);									\n"
				"  highp vec2 room = 0.5 * (size - vec2(uTile.x, 0.0));					\n"
				"  highp float away = 0.0;													\n"
				"  if (uTile.y > 0.0) {														\n"
				"    base = mid.y - 0.5 * uTile.y;											\n"
				"    q.y = base + mod(p.y - base, uTile.y);									\n"
				"    room.y = 0.5 * (size.y - uTile.y);										\n"
				"  } else {																	\n"
				"    q.y = clamp(p.y, uWindow.y + 0.5, uWindow.w - 0.5);					\n"
				"    away = abs(p.y - q.y) / max(abs(uTile.w), 1e-6);						\n"
				"  }																		\n"
				// Blurred no wider than the room around that period
				"  highp float limit = max(0.5, min(room.x, room.y));						\n"
				"  highp float len = max(length(pdx), length(pdy));						\n"
				"  if (len > limit) {														\n"
				"    pdx *= limit / len;													\n"
				"    pdy *= limit / len;													\n"
				"  }																		\n"
				"  lowp vec3 color = textureGrad(uTex0, q / uTexSize, pdx / uTexSize, pdy / uTexSize).rgb;	\n"
				// Near straight up and down the texture narrows to a point: its mean
				// colour there; with no period down, the rows' mean away from the window
				"  if (uTile.y > 0.0) {														\n"
				"    highp float pole = smoothstep(0.87, 1.4, abs(pitch));					\n"
				"    if (pole > 0.0)														\n"
				"      color = mix(color, vrMean(), pole);									\n"
				"  } else {																	\n"
				"    color = mix(color, vrRowMean(q.y), smoothstep(0.0, 0.25, away));		\n"
				"  }																		\n"
				"  return color;															\n"
				"}																			\n"
				"void main()																\n"
				"{																			\n"
				"  highp vec3 q = vec3(vTexCoord0 * uTexSize, 1.0);\n"
				"  highp vec3 d = vec3(dot(uEye[0], q), dot(uEye[1], q), dot(uEye[2], q));\n"
				"  if (uMode == 4) {														\n"
				"    fragColor = vec4(vrTile(d), 1.0);										\n"
				"    return;																\n"
				"  }																		\n"
				"  highp float front = -d.z;												\n"
				"  highp vec2 t = d.xy / max(front, 1e-6);									\n"
				"  highp vec2 uv = vrUV(t);													\n"
				"  highp vec2 uvdx = dFdx(uv), uvdy = dFdy(uv);								\n"
				"  if (front > 1e-6 && t.x >= uTangents.x && t.x <= uTangents.y &&			\n"
				"      t.y >= uTangents.z && t.y <= uTangents.w) {							\n"
				"    fragColor = vec4(textureGrad(uTex0, uv, uvdx, uvdy).rgb, 1.0);			\n"
				"    return;																\n"
				"  }																		\n"
				"  if (uMode == 0) {														\n"
				"    fragColor = vec4(0.0, 0.0, 0.0, 1.0);									\n"
				"    return;																\n"
				"  }																		\n"
				"  if (uMode == 1) {														\n"
				"    fragColor = vec4(vrMean(), 1.0);										\n"
				"    return;																\n"
				"  }																		\n"
				// The nearest direction of the window: yaw within its sides,
				// then the elevation within its top and bottom
				"  highp float yaw = atan(d.x, front);										\n"
				"  highp float pitch = atan(d.y, length(d.xz));								\n"
				"  highp float yawc = clamp(yaw, atan(uTangents.x), atan(uTangents.y));		\n"
				"  highp float ty = tan(pitch) / cos(yawc);									\n"
				"  highp vec2 tc = vec2(tan(yawc), clamp(ty, uTangents.z, uTangents.w));	\n"
				"  highp vec2 uvc = vrUV(tc);\n"
				"  highp float away = max(abs(yaw - yawc), abs(atan(ty) - atan(tc.y)));\n"
				// The edge, sampled within the window: a bilinear sample of level L
				// reaches 2^L texels each way, the window / 8 at uLod. (Blurring it
				// more with distance frames the window.)
				"  highp float lod = 1.0;\n"
				"  highp float hw = min(exp2(lod - uLod) * 0.125 * (uWindow.z - uWindow.x),\n"
				"    0.5 * min(uWindow.z - uWindow.x, uWindow.w - uWindow.y));\n"
				"  highp vec2 pc = clamp(uvc * uTexSize, uWindow.xy + hw, uWindow.zw - hw);\n"
				"  lowp vec3 edge = textureLod(uTex0, pc / uTexSize, lod).rgb;\n"
				"  if (uMode == 2) {\n"
				"    fragColor = vec4(edge, 1.0);\n"
				"    return;\n"
				"  }\n"
				"  lowp vec3 row = vrRowMean(uvc.y * uTexSize.y);							\n"
				"  fragColor = vec4(mix(edge, row, smoothstep(0.0, 0.25, away)), 1.0);		\n"
			;
		}
	};

	/*---------------SpecialShader-------------*/

	template<class VertexBody, class FragmentBody, class Base = graphics::ShaderProgram>
	class SpecialShader : public Base
	{
	public:
		SpecialShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd = nullptr)
			: m_program(0)
			, m_useProgram(_useProgram)
		{
			VertexBody vertexBody(_glinfo);
			FragmentBody fragmentBody(_glinfo);

			std::stringstream ssVertexShader;
			_vertexHeader->write(ssVertexShader);
			vertexBody.write(ssVertexShader);

			std::stringstream ssFragmentShader;
			_fragmentHeader->write(ssFragmentShader);
			fragmentBody.write(ssFragmentShader);
			if (_fragmentEnd != nullptr)
				_fragmentEnd->write(ssFragmentShader);

			m_program =
				graphics::ObjectHandle(Utils::createRectShaderProgram(ssVertexShader.str().data(), ssFragmentShader.str().data()));
		}

		~SpecialShader()
		{
			m_useProgram->useProgram(graphics::ObjectHandle::null);
			glDeleteProgram(GLuint(m_program));
		}

		void activate() override {
			m_useProgram->useProgram(m_program);
			gDP.changed |= CHANGED_COMBINE;
		}

	protected:
		graphics::ObjectHandle m_program;
		opengl::CachedUseProgram * m_useProgram;
	};

	/*---------------ShadowMapShader-------------*/

	typedef SpecialShader<VertexShaderRectNocolor, ShadowMapFragmentShader> ShadowMapShaderBase;

	class ShadowMapShader : public ShadowMapShaderBase
	{
	public:
		ShadowMapShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader)
			: ShadowMapShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader)
			, m_locFog(-1)
			, m_locZlut(-1)
			, m_locTlut(-1)
			, m_locDepthImage(-1)
		{
			m_useProgram->useProgram(m_program);
			m_locFog = glGetUniformLocation(GLuint(m_program), "uFogColor");
			m_locZlut = glGetUniformLocation(GLuint(m_program), "uZlutImage");
			m_locTlut = glGetUniformLocation(GLuint(m_program), "uTlutImage");
			m_locDepthImage = glGetUniformLocation(GLuint(m_program), "uDepthImage");
			m_locVertexOffset = glGetUniformLocation(GLuint(m_program), "uVertexOffset");

			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}

		void activate() override {
			ShadowMapShaderBase::activate();
			glUniform4fv(m_locFog, 1, &gDP.fogColor.r);
			glUniform1i(m_locZlut, int(graphics::textureIndices::ZLUTTex));
			glUniform1i(m_locTlut, int(graphics::textureIndices::PaletteTex));
			glUniform1i(m_locDepthImage, 0);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			const bool isNativeRes = config.frameBufferEmulation.nativeResFactor == 1 && config.video.multisampling == 0;
			const float vertexOffset = isNativeRes ? 0.5f : 0.0f;
			glUniform2f(m_locVertexOffset, vertexOffset, vertexOffset);
			g_paletteTexture.update();
		}

	private:
		int m_locFog;
		int m_locZlut;
		int m_locTlut;
		int m_locDepthImage;
		int m_locVertexOffset;
	};

	/*---------------FXAAShader-------------*/

	typedef SpecialShader<FXAAVertexShader, FXAAFragmentShader> FXAAShaderBase;

	class FXAAShader : public FXAAShaderBase
	{
	public:
		FXAAShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: FXAAShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			m_textureSizeLoc = glGetUniformLocation(GLuint(m_program), "uTextureSize");
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}

		void activate() override {
			FXAAShaderBase::activate();
			FrameBuffer * pBuffer = frameBufferList().findBuffer(*REG.VI_ORIGIN & 0xffffff);
			if (pBuffer != nullptr && pBuffer->m_pTexture != nullptr &&
				(m_width != pBuffer->m_pTexture->width || m_height != pBuffer->m_pTexture->height)) {
				m_width = pBuffer->m_pTexture->width;
				m_height = pBuffer->m_pTexture->height;
				glUniform2f(m_textureSizeLoc, GLfloat(m_width), GLfloat(m_height));
			}
		}

	private:
		int m_textureSizeLoc = -1;
		u16 m_width = 0;
		u16 m_height = 0;
	};

	/*---------------TexrectDrawerShader-------------*/

	class TexrectDrawerShaderDraw : public graphics::TexrectDrawerShaderProgram
	{
	public:
		TexrectDrawerShaderDraw(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader)
			: m_program(0)
			, m_useProgram(_useProgram)
			, m_depth(0)
		{
			VertexShaderTexturedRect vertexBody(_glinfo);
			std::stringstream ssVertexShader;
			_vertexHeader->write(ssVertexShader);
			vertexBody.write(ssVertexShader);

			std::stringstream ssFragmentShader;
			_fragmentHeader->write(ssFragmentShader);

			if (config.texture.bilinearMode == BILINEAR_STANDARD) {
				TexrectDrawerTexBilinearFilter filter(_glinfo);
				filter.write(ssFragmentShader);
			} else {
				TexrectDrawerTex3PointFilter filter(_glinfo);
				filter.write(ssFragmentShader);
			}

			TexrectDrawerFragmentDraw fragmentMain(_glinfo);
			fragmentMain.write(ssFragmentShader);

			m_program =
				graphics::ObjectHandle(Utils::createRectShaderProgram(ssVertexShader.str().data(), ssFragmentShader.str().data()));

			m_useProgram->useProgram(m_program);
			GLint loc = glGetUniformLocation(GLuint(m_program), "uTex0");
			assert(loc >= 0);
			glUniform1i(loc, 0);
			m_textureSizeLoc = glGetUniformLocation(GLuint(m_program), "uTextureSize");
			m_enableAlphaTestLoc = glGetUniformLocation(GLuint(m_program), "uEnableAlphaTest");
			m_primDepthLoc = glGetUniformLocation(GLuint(m_program), "uPrimDepth");
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}

		~TexrectDrawerShaderDraw()
		{
			m_useProgram->useProgram(graphics::ObjectHandle::null);
			glDeleteProgram(GLuint(m_program));
		}

		void activate() override
		{
			m_useProgram->useProgram(m_program);
			if (m_primDepthLoc >= 0) {
				const GLfloat depth = gDP.otherMode.depthSource == G_ZS_PRIM ? gDP.primDepth.z : 0.0f;
				if (depth != m_depth) {
					m_depth = depth;
					glUniform1f(m_primDepthLoc, m_depth);
				}
			}
			gDP.changed |= CHANGED_COMBINE;
		}

		void setTextureSize(u32 _width, u32 _height) override
		{
			if (m_textureSizeLoc < 0)
				return;
			m_useProgram->useProgram(m_program);
			glUniform2f(m_textureSizeLoc, (GLfloat)_width, (GLfloat)_height);
			gDP.changed |= CHANGED_COMBINE;
		}

		void setEnableAlphaTest(int _enable) override
		{
			m_useProgram->useProgram(m_program);
			glUniform1i(m_enableAlphaTestLoc, _enable);
			gDP.changed |= CHANGED_COMBINE;
		}

	protected:
		graphics::ObjectHandle m_program;
		opengl::CachedUseProgram * m_useProgram;
		GLint m_enableAlphaTestLoc;
		GLint m_textureSizeLoc;
		GLint m_primDepthLoc;
		GLfloat m_depth;
	};

	typedef SpecialShader<VertexShaderTexturedRect, TexrectDrawerFragmentClear> TexrectDrawerShaderClear;

	/*---------------TexrectCopyShader-------------*/

	typedef SpecialShader<VertexShaderTexturedRect, TexrectUpscaleCopy> TexrectUpscaleCopyShaderBase;

	class TexrectUpscaleCopyShader : public TexrectUpscaleCopyShaderBase
	{
	public:
		TexrectUpscaleCopyShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: TexrectUpscaleCopyShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			const int texLoc = glGetUniformLocation(GLuint(m_program), "uTex0");
			glUniform1i(texLoc, 0);
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}
	};

	typedef SpecialShader<VertexShaderTexturedRect, TexrectDownscaleCopy> TexrectDownscaleCopyShaderBase;

	class TexrectDownscaleCopyShader : public TexrectDownscaleCopyShaderBase
	{
	public:
		TexrectDownscaleCopyShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: TexrectDownscaleCopyShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			const int texLoc = glGetUniformLocation(GLuint(m_program), "uTex0");
			glUniform1i(texLoc, 0);
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}
	};

	/*---------------TexrectColorAndDepthCopyShader-------------*/

	typedef SpecialShader<VertexShaderTexturedRect, TexrectColorAndDepthUpscaleCopy> TexrectColorAndDepthUpscaleCopyShaderBase;

	class TexrectColorAndDepthUpscaleCopyShader : public TexrectColorAndDepthUpscaleCopyShaderBase
	{
	public:
		TexrectColorAndDepthUpscaleCopyShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: TexrectColorAndDepthUpscaleCopyShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			const int texLoc0 = glGetUniformLocation(GLuint(m_program), "uTex0");
			glUniform1i(texLoc0, 0);
			const int texLoc1 = glGetUniformLocation(GLuint(m_program), "uTex1");
			glUniform1i(texLoc1, 1);
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}
	};

	typedef SpecialShader<VertexShaderTexturedRect, TexrectColorAndDepthDownscaleCopy> TexrectColorAndDepthDownscaleCopyShaderBase;

	class TexrectColorAndDepthDownscaleCopyShader : public TexrectColorAndDepthDownscaleCopyShaderBase
	{
	public:
		TexrectColorAndDepthDownscaleCopyShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: TexrectColorAndDepthDownscaleCopyShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			const int texLoc0 = glGetUniformLocation(GLuint(m_program), "uTex0");
			glUniform1i(texLoc0, 0);
			const int texLoc1 = glGetUniformLocation(GLuint(m_program), "uTex1");
			glUniform1i(texLoc1, 1);
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}
	};

	/*---------------PostProcessorShader-------------*/

	typedef SpecialShader<VertexShaderTexturedRect, GammaCorrection> GammaCorrectionShaderBase;

	class GammaCorrectionShader : public GammaCorrectionShaderBase
	{
	public:
		GammaCorrectionShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: GammaCorrectionShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			const int texLoc = glGetUniformLocation(GLuint(m_program), "uTex0");
			glUniform1i(texLoc, 0);
			const int levelLoc = glGetUniformLocation(GLuint(m_program), "uGammaCorrectionLevel");
			assert(levelLoc >= 0);
			const f32 gammaLevel = (config.gammaCorrection.force != 0) ? config.gammaCorrection.level : 2.0f;
			glUniform1f(levelLoc, gammaLevel);
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}
	};

	/*---------------TexrectDrawerShader-------------*/

	typedef SpecialShader<VertexShaderTexturedRect, TextDraw, graphics::TextDrawerShaderProgram> TextDrawerShaderBase;

	class TextDrawerShader : public TextDrawerShaderBase
	{
	public:
		TextDrawerShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: TextDrawerShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			const int texLoc = glGetUniformLocation(GLuint(m_program), "uTex0");
			glUniform1i(texLoc, 0);
			m_colorLoc = glGetUniformLocation(GLuint(m_program), "uColor");
			glUniform4fv(m_colorLoc, 1, config.font.colorf);
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}

		void setTextColor(float * _color) override {
			m_useProgram->useProgram(m_program);
			glUniform4fv(m_colorLoc, 1, _color);
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}

	private:
		int m_colorLoc;
	};

	/*---------------VRBackgroundShader-------------*/

	typedef SpecialShader<VertexShaderTexturedRect, VRBackgroundFragment, graphics::VRBackgroundShaderProgram> VRBackgroundShaderBase;

	class VRBackgroundShader : public VRBackgroundShaderBase
	{
	public:
		VRBackgroundShader(const opengl::GLInfo & _glinfo,
			opengl::CachedUseProgram * _useProgram,
			const ShaderPart * _vertexHeader,
			const ShaderPart * _fragmentHeader,
			const ShaderPart * _fragmentEnd)
			: VRBackgroundShaderBase(_glinfo, _useProgram, _vertexHeader, _fragmentHeader, _fragmentEnd)
		{
			m_useProgram->useProgram(m_program);
			glUniform1i(glGetUniformLocation(GLuint(m_program), "uTex0"), 0);
			m_texSizeLoc = glGetUniformLocation(GLuint(m_program), "uTexSize");
			m_eyeLoc = glGetUniformLocation(GLuint(m_program), "uEye");
			m_projectLoc = glGetUniformLocation(GLuint(m_program), "uProject");
			m_tangentsLoc = glGetUniformLocation(GLuint(m_program), "uTangents");
			m_windowLoc = glGetUniformLocation(GLuint(m_program), "uWindow");
			m_modeLoc = glGetUniformLocation(GLuint(m_program), "uMode");
			m_lodLoc = glGetUniformLocation(GLuint(m_program), "uLod");
			m_tileLoc = glGetUniformLocation(GLuint(m_program), "uTile");
			m_useProgram->useProgram(graphics::ObjectHandle::null);
		}

		void setParameters(const graphics::VRBackgroundParameters & _params) override
		{
			m_useProgram->useProgram(m_program);
			glUniform2f(m_texSizeLoc, _params.texSize[0], _params.texSize[1]);
			glUniform3fv(m_eyeLoc, 3, &_params.eye[0][0]);
			glUniform4fv(m_projectLoc, 1, _params.project);
			glUniform4fv(m_tangentsLoc, 1, _params.tangents);
			glUniform4fv(m_windowLoc, 1, _params.window);
			glUniform1i(m_modeLoc, _params.mode);
			glUniform1f(m_lodLoc, _params.lod);
			glUniform4fv(m_tileLoc, 1, _params.tile);
		}

	private:
		int m_texSizeLoc = -1, m_eyeLoc = -1, m_projectLoc = -1, m_tangentsLoc = -1;
		int m_windowLoc = -1, m_modeLoc = -1, m_lodLoc = -1, m_tileLoc = -1;
	};

	/*---------------SpecialShadersFactory-------------*/

	SpecialShadersFactory::SpecialShadersFactory(const opengl::GLInfo & _glinfo,
												opengl::CachedUseProgram * _useProgram,
												const ShaderPart * _vertexHeader,
												const ShaderPart * _fragmentHeader,
												const ShaderPart * _fragmentEnd)
		: m_glinfo(_glinfo)
		, m_vertexHeader(_vertexHeader)
		, m_fragmentHeader(_fragmentHeader)
		, m_fragmentEnd(_fragmentEnd)
		, m_useProgram(_useProgram)
	{
	}

	graphics::ShaderProgram * SpecialShadersFactory::createShadowMapShader() const
	{
		if (m_glinfo.isGLES2)
			return nullptr;

		return new ShadowMapShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader);
	}

	graphics::TexrectDrawerShaderProgram * SpecialShadersFactory::createTexrectDrawerDrawShader() const
	{
		return new TexrectDrawerShaderDraw(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader);
	}

	graphics::ShaderProgram * SpecialShadersFactory::createTexrectDrawerClearShader() const
	{
		return new TexrectDrawerShaderClear(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader);
	}

	graphics::ShaderProgram * SpecialShadersFactory::createTexrectUpscaleCopyShader() const
	{
		return new TexrectUpscaleCopyShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

	graphics::ShaderProgram * SpecialShadersFactory::createTexrectColorAndDepthUpscaleCopyShader() const
	{
		if (m_glinfo.isGLES2)
			return nullptr;

		return new TexrectColorAndDepthUpscaleCopyShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

	graphics::ShaderProgram * SpecialShadersFactory::createTexrectDownscaleCopyShader() const
	{
		return new TexrectDownscaleCopyShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

	graphics::ShaderProgram * SpecialShadersFactory::createTexrectColorAndDepthDownscaleCopyShader() const
	{
		if (m_glinfo.isGLES2)
			return nullptr;

		return new TexrectColorAndDepthDownscaleCopyShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

	graphics::VRBackgroundShaderProgram * SpecialShadersFactory::createVRBackgroundShader() const
	{
		if (m_glinfo.isGLESX)
			return nullptr;
		return new VRBackgroundShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

	graphics::ShaderProgram * SpecialShadersFactory::createGammaCorrectionShader() const
	{
		return new GammaCorrectionShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

	graphics::ShaderProgram * SpecialShadersFactory::createFXAAShader() const
	{
		return new FXAAShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

	graphics::TextDrawerShaderProgram * SpecialShadersFactory::createTextDrawerShader() const
	{
		return new TextDrawerShader(m_glinfo, m_useProgram, m_vertexHeader, m_fragmentHeader, m_fragmentEnd);
	}

}
