#include "$ENGINE$/ShadowProjectionCommon.bslinc"

shader ShadowProjectStencil
{
	mixin ShadowProjectionCommon;

	variations
	{
		NEEDS_TRANSFORM = { true, false };
		USE_ZFAIL_STENCIL = { true, false };
	};		
	
	depth
	{
		write = false;
	};
	
	blend
	{
		target
		{
			writemask = empty;
		};
	};	
	
	raster
	{
		cull = none;
		clip = false; // The stencil is only correct if the near and far plane don't cut the shadow frustum open
	};
	
	#if USE_ZFAIL_STENCIL
	stencil
	{
		enabled = true;
		front = { keep, incwrap, keep, always };
		back = { keep, decwrap, keep, always };
		writemask = 0x7F;
	};
	#else
	stencil
	{
		enabled = true;
		front = { keep, keep, incwrap, always };
		back = { keep, keep, decwrap, always };
		writemask = 0x7F;
	};	
	#endif
};
