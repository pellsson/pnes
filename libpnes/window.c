#include "extern.h"

#include <SDL2/SDL.h>

#define WINDOW_WIDTH 800

#define errcheck(x) \
	if(0 != (x)) \
	{ \
		errorf("Failed: %s\n", #x); \
		return false; \
	}

static SDL_Renderer *renderer = NULL;
static SDL_Window *window = NULL;

bool sdl_initialize(i32 width, i32 height)
{
	errcheck(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS));
	errcheck(SDL_CreateWindowAndRenderer(width, height, 0, &window, &renderer));
	return true;
}

void PrintKeyInfo( SDL_KeyboardEvent *key ){
	/* Is it a release or a press? */
	if( key->type == SDL_KEYUP )
		printf( "Release:- " );
	else
		printf( "Press:- " );

	/* Print the hardware scancode first */
	printf( "Scancode: 0x%02X", key->keysym.scancode );
	/* Print the name of the key */
	printf( ", Name: %s\n", SDL_GetKeyName( key->keysym.sym ) );
	/* We want to print the unicode info, but we need to make */
	/* sure its a press event first (remember, release events */
	/* don't have unicode info                                */
	if( key->type == SDL_KEYDOWN ){
		/* If the Unicode value is less than 0x80 then the    */
		/* unicode value can be used to get a printable       */
		/* representation of the key, using (char)unicode.    */
	printf("Physical %s key acting as %s key",
	  SDL_GetScancodeName(key->keysym.scancode),
	  SDL_GetKeyName(key->keysym.sym));    }
	printf( "\n" );
	/* Print modifier info */
	int mod = key->keysym.mod;
	printf( "Modifers: " );

	/* If there are none then say so and return */
	if( mod == KMOD_NONE ){
		printf( "None\n" );
		return;
	}

	/* Check for the presence of each SDLMod value */
	/* This looks messy, but there really isn't    */
	/* a clearer way.                              */
	if( mod & KMOD_NUM ) printf( "NUMLOCK " );
	if( mod & KMOD_CAPS ) printf( "CAPSLOCK " );
	if( mod & KMOD_LCTRL ) printf( "LCTRL " );
	if( mod & KMOD_RCTRL ) printf( "RCTRL " );
	if( mod & KMOD_RSHIFT ) printf( "RSHIFT " );
	if( mod & KMOD_LSHIFT ) printf( "LSHIFT " );
	if( mod & KMOD_RALT ) printf( "RALT " );
	if( mod & KMOD_LALT ) printf( "LALT " );
	if( mod & KMOD_CTRL ) printf( "CTRL " );
	if( mod & KMOD_SHIFT ) printf( "SHIFT " );
	if( mod & KMOD_ALT ) printf( "ALT " );
	printf( "\n" );
}


bool sdl_update(void)
{
	SDL_Event event;

	while(SDL_PollEvent(&event))
	{
		if(SDL_QUIT == event.type)
		{
			return false;
		}
		else if(SDL_KEYDOWN == event.type)
		{
			PrintKeyInfo(&event.key);
		}
		else if(SDL_KEYUP == event.type)
		{
			PrintKeyInfo(&event.key);
		}
	}

	return true;
}

void sdl_redraw(void)
{
	SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
	SDL_RenderClear(renderer);
	SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
	for(i32 i = 0; i < WINDOW_WIDTH; ++i)
	{
		SDL_RenderDrawPoint(renderer, i, i);
	}
	SDL_RenderPresent(renderer);
}

void sdl_destroy(void)
{
	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	SDL_Quit();
}

int main()
{
	sdl_initialize(WINDOW_WIDTH, WINDOW_WIDTH);
	while(sdl_update())
	{
		sdl_redraw();
	}
	sdl_destroy();

	return 0;
}



