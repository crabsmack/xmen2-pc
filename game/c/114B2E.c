/* BioNpc_DrawStunned - a stunned BIONPC's draw-list function (BioNpc_TakeDamage puts it in its
 * node): the psychic effect flickers over it (Spr_EmitFlicker: g_PsylockeFxSpr's tiles by
 * Tbl_SprSizeTailTile, flicker mask 3, palette 3, flipped by V-blank bits 2 and 4); the body
 * itself (class slot +$1A Draw) only while it has health or more than 15 stun frames are left.
 *
 * self: the object. */
#include "xmen2.h"

void BioNpc_DrawStunned(register BioNpc *self)
{
	register short left = self->stun & 0x3FFF;

#if defined(XMEN2_NATIVE)
	{	/* phase 7: a player 3-4 Psylocke's effect has her tiles by player 2's numbers (Psylocke_Init
		   in her context): drawn in hers, from her own tiles, not player 2's (issue #9's class) */
		int k = 0, token = 0;

		if (g_opt.players > 2)
			for (k = g_opt.players; k >= 3; k--)
				if ((void *)g_PsylockeFxSpr == (void *)&((Psylocke *)PLAYER34(k))->fxSpr)
					break;
		if (k >= 3)
			token = P34_Switch(k);
		else
			k = 0;
		Spr_EmitFlicker((Actor *)self, (u8 *)CODEPTR(Tbl_SprSizeTailTile), g_PsylockeFxSpr, 1, 3, 3, 2, 4);
		P34_SwitchBack(k, token);
	}
#else
	Spr_EmitFlicker((Actor *)self, (u8 *)CODEPTR(Tbl_SprSizeTailTile), g_PsylockeFxSpr, 1, 3, 3, 2, 4);
#endif
	if (self->health > 0 || left > 15)
		(*self->cls->method[5])(self);	/* +$1A Draw */
}
