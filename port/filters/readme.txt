Picture filters

Each .glsl file in this folder is one filter: copy more here and they appear in the menu of every game, 3DS and DS (Graphics, Filter).
The eleven that come with the program are here to be read and changed; one deleted from here is still in the menu, as it was,
and a newer version of the program brings those you have not changed up to date.

A filter is one function of GLSL, the colour of each point of a screen as it is shown:

    // name: My filter
    // about: What it does, in a line. (These lines are optional.)
    vec3 filter_at(vec2 p) {
        return pixel(p);
    }

p is where that point is in the screen, in the game's own pixels: 0,0 is the top left corner, and 10.5,3.5 the middle of a pixel.
It can use:

    vec3 pixel(vec2 p)     the colour of the pixel that p is in
    vec3 before(vec2 p)    the same in the picture before this one
    vec3 soft(vec2 p)      the colours around p, blended
    vec3 softer(vec2 p)    the same, from the game's own pixels: faster, for reading many points around p
    vec3 sharp(vec2 p)     the picture with nothing done to it: flat pixels, or its 3D as large as it was drawn
    float bright(vec3 c)   how bright a colour is, 0 to 1
    PICTURE                the screen's size in pixels (a DS's is 256,192)
    SCALE                  how many of the display's pixels each one takes, across and down
    FRAME                  the picture's number, for what moves
    gl_FragCoord.xy        the display's own pixel

With the line "// 3d: as it is" the filter changes only what is made of pixels, and leaves alone a DS game's 3D drawn larger.

A filter takes some of the graphics chip's time at each picture: the more it reads and works out for each point, the more. While one is
chosen, its row in the menu says how much, measured in the game as it is ("Measured now"). A Switch has 16.7 ms for each picture.

The console compiles a filter the first time it is chosen (a second or two) and keeps it in the folder "compiled". When one can't be
compiled the menu says so, and the reason is in the game's log.txt. Files made for Toronja Loader GBA work here too, but for one that
begins with #version.
