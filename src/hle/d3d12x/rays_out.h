// rays_out.h (2026-12-27): the low graphics setting has no rays. GDK_PLAY_NO_RAYS=1, or GDK_PLAY_MODE=1 without GDK_PLAY_NO_RAYS=0; off by default, and it is NOT the title's own picture.
// What the title's rays make: light that surfaces throw on each other (probes on the screen, gathered over the pictures by program 7a784d90), the light kept for places in the world (three such caches), the
// reflections with their denoiser, a material program for every kind of surface a ray meets, and the trees they walk. All rays with everything behind them took the chip 70 to 110 ms a picture (exec380, one
// by one). None of these programs runs: what they write is read by each other and by nobody else, but for three things, and these a small program of ours writes:
//   the light     (where 7a784d90 stood)  the image the lighting draws multiply with a surface's colour, the one for the back of thin things, and the one for what a surface mirrors;
//   the glass     (ebacebc4)              what glass and water mirror;
//   the haze      (6cd76470)              the light in the air, 32 x 16 x 64;
//   the sea (b64fda70) what water mirrors, an image of its own (0x9fe220000; 2026-12-28).
// (2026-12-28) Outside, what the camera does not see is mostly sky. Two images of the title's know it, and no ray is needed for them: the light of the sky for places on the map (128 x 128, seven layers: nine
// numbers a colour, 60d2a8d5 writes them) and the sky around the camera (a cube of 128, 778d004e). GDK_PLAY_WHITE: outside, where the title itself says that the camera stands in no room, the sky lights every place for
// the part of its sphere that no patch covers (shadows had been black, and the exposure had run up to white when the sun came), and the record that the white of the picture is found by names its colour. GDK_PLAY_WATER: the sea,
// and outside the glass, mirror the sky by direction, and what a few steps through the depth find of the picture; the light in the air came to nothing before (its two images were taken for each other), and water takes its own colour from it.
// (2026-12-28, later) What the camera sees of the sea is put into the picture by four draws (69289 to 69292; its waves and foam before them by 69276), and their numbers stand in memory of the title's: 53957 writes {6 for each
// tile of 128 x 128 pixels, 0 instances}, 53961 marks the tiles that hold water and makes it one instance; 53959 does the same for glass. All three were on the list as reflections, for the rays begin with them: so the draws had 0
// instances, and the sea was missing in every picture of the low setting (what one saw was the bottom, and black where the title does not light it, for water covers it). They run now (Is::tiles); GDK_PLAY_SEA_TILES=0: as before.
// And 139 materials of what rays meet that the story shows later than the first list was made (kLater): GDK_PLAY_LATER_HITS=0: as before.
// And one of the caches has two readers more, glass and the program that finds the white of the picture (68a5bdc5: the colour of the light around the camera; without any it took daylight, and rooms at sunset
// came out more orange than the title shows them): every place in it names one record now, and that holds the light near the camera.
// Our light: every lit thing throws light on what is around it, and the last picture shows them. It is made small (cells of 32 x 32 pixels, each a patch in space, by the depth); for every 16 x 16 pixels all
// patches are summed up by the angle they are seen under from there, and by direction (four numbers a colour); each pixel reads that along its surface's normal, times the title's own shade of small places. The
// part of the half sphere that no patch covers counts like the rest, so nothing goes black, a wall gets nothing from what lies behind it, and nothing is brighter than what throws the light. It is in the units
// of the last picture, moved to the exposure of this one, so there is no number that fits one scene only. On recorded pictures (T/): brightness of the light at 10 / 33 / 50 / 67 / 90 % of the pixels,
// ours against the title's: prison cell 0.048 0.073 0.087 0.105 0.27 to 0.051 0.076 0.097 0.139 0.36; its dark picture 0.016 0.020 0.025 0.044 0.22 to 0.011 0.017 0.021 0.028 0.25.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <vector>

namespace gdk::hle::d3d12x::rays_out {

enum class Is : uint8_t { none, probes, caches, mirrors, hits, trees, climb, picture, balance, light, glass, fog, water, tiles, kinds };  // climb: left out for the top trees; picture, balance: run, and name the lit picture; one of the caches; tiles: run
inline constexpr const char* kNames[] = {"", "probes on the screen", "light kept for places", "reflections", "materials of what rays meet", "trees renewed", "top trees", "", "", "", "", "", "", ""};
struct One { uint64_t key; Is is; uint32_t us; };  // the first 16 digits of the program's key (lean_code_key); us: the chip's time for one dispatch, mean of exec380 (0: too little to be timed)
inline constexpr One kPrograms[] = {
    {0x00c87ba4a127131full, Is::caches, 0}, {0x015fc3fd34603bd0ull, Is::mirrors, 0}, {0x017d15e53cab42a8ull, Is::mirrors, 740}, {0x0298031ddcac96bfull, Is::hits, 0}, {0x02dea641e6b1c6f9ull, Is::hits, 243},
    {0x03258077a076b8bcull, Is::hits, 580}, {0x03679d1cda949dcaull, Is::hits, 0}, {0x03af8ef09729ceabull, Is::hits, 0}, {0x044d744b568200c1ull, Is::hits, 0}, {0x048b4fd0c612392eull, Is::hits, 0},
    {0x051e572ddaefe1dcull, Is::hits, 0}, {0x058cee50f1881f0eull, Is::hits, 169}, {0x05912fccc42e3046ull, Is::hits, 0}, {0x05c23cdb2cd18877ull, Is::hits, 78}, {0x05ccb2d5ed5bf7a3ull, Is::hits, 0},
    {0x0600c1ecfc113d5bull, Is::hits, 0}, {0x0618796b0e093aa2ull, Is::hits, 0}, {0x06e787dd79280575ull, Is::caches, 0}, {0x06ea141c26035b80ull, Is::caches, 0}, {0x076857211bdb77bbull, Is::hits, 434},
    {0x07dc8241154bee83ull, Is::hits, 272}, {0x0976ae06a8aa5381ull, Is::caches, 0}, {0x0a9523cfed8251a2ull, Is::mirrors, 0}, {0x0ad99404568385b7ull, Is::hits, 0}, {0x0b05d3c7b0dd8bb3ull, Is::hits, 326},
    {0x0c04356850c6670eull, Is::hits, 0}, {0x0cab41fe4a62a266ull, Is::hits, 0}, {0x0cc4f19a8904cabbull, Is::hits, 982}, {0x0e036fd815ed9623ull, Is::hits, 0}, {0x0e96ab73806c511eull, Is::hits, 0},
    {0x0ef857bdc644f636ull, Is::caches, 0}, {0x0fbeaca2043decfeull, Is::hits, 0}, {0x0fe9a234df0b10ceull, Is::hits, 0}, {0x101915cedf43ed49ull, Is::hits, 0}, {0x105575a2e1d43c54ull, Is::caches, 0},
    {0x105f732f82e4583dull, Is::hits, 0}, {0x1067c6fd5b544fd8ull, Is::hits, 206}, {0x1114d055a5a03c2dull, Is::hits, 0}, {0x12f29efedc7c4c8dull, Is::hits, 0}, {0x130466634531b0aaull, Is::hits, 271},
    {0x135ac73073941092ull, Is::hits, 0}, {0x1472b7ab335620c4ull, Is::hits, 0}, {0x14ed10bb9784470dull, Is::hits, 0}, {0x157d2a3df36f5ffcull, Is::hits, 0}, {0x15a4ff97063d31b8ull, Is::hits, 0},
    {0x16f5a1ba20aebec4ull, Is::caches, 0}, {0x17178319c0892e4aull, Is::caches, 0}, {0x17ec10b3827a3484ull, Is::caches, 0}, {0x17eee1d49709321dull, Is::hits, 0}, {0x19ec2ee07c8081faull, Is::hits, 0},
    {0x1a5c2e0e1ba34797ull, Is::hits, 0}, {0x1a8a84cdbf264d08ull, Is::hits, 0}, {0x1aab002fed4729eaull, Is::hits, 0}, {0x1add79beabe5f9e5ull, Is::hits, 0}, {0x1b868c23ffe77760ull, Is::hits, 0},
    {0x1c56a6c0720a8dc6ull, Is::hits, 0}, {0x1c71fc38bf068dc1ull, Is::caches, 0}, {0x1d0be518e0a295b6ull, Is::hits, 0}, {0x1e3a0e90ce914442ull, Is::hits, 0}, {0x1e7a78132be0e5fdull, Is::hits, 0},
    {0x1e8b64215f8666fbull, Is::hits, 0}, {0x1ea4d11044a565c8ull, Is::hits, 0}, {0x1ee54bb293acc6e8ull, Is::hits, 0}, {0x1faf0bec1206fda7ull, Is::hits, 0}, {0x1fc32d769b9e7e3eull, Is::hits, 198},
    {0x201293d164622f58ull, Is::hits, 0}, {0x203a9024fb7b48eaull, Is::hits, 0}, {0x20f71ecb74637d28ull, Is::hits, 315}, {0x2343de3198b4a6ceull, Is::caches, 0}, {0x237d2bb4de74cf06ull, Is::hits, 0},
    {0x23c8e3d194f6c2a1ull, Is::hits, 0}, {0x23ed6ba267178ceaull, Is::probes, 0}, {0x23f814e72fad88d4ull, Is::probes, 8723}, {0x24118b8b7e32c8dbull, Is::hits, 209}, {0x2412b2b35d0adbcfull, Is::tiles, 0},
    {0x243f25e19e4dc5dcull, Is::hits, 0}, {0x253020b558e8c546ull, Is::trees, 3028}, {0x255ce45ca391c474ull, Is::hits, 261}, {0x25bc259fbd5c759dull, Is::hits, 0}, {0x26380354ffb3ca4cull, Is::hits, 0},
    {0x266d798e4ddc4b33ull, Is::hits, 153}, {0x267e53b2213bb36bull, Is::hits, 0}, {0x26ea10ba9b75befbull, Is::hits, 0}, {0x274a810a0f8e550cull, Is::hits, 0}, {0x27fae1dbc029d234ull, Is::hits, 271},
    {0x2845f84648c5b747ull, Is::hits, 0}, {0x288e7cee16971cfeull, Is::hits, 245}, {0x293606f70bab7a2cull, Is::hits, 0}, {0x29a4369bd8922097ull, Is::hits, 0}, {0x29db808ac55aad10ull, Is::hits, 0},
    {0x2aab02ebca4871c0ull, Is::hits, 0}, {0x2ab429ec52da2c79ull, Is::hits, 0}, {0x2b44135e91336e7eull, Is::hits, 0}, {0x2c2044ce2205f003ull, Is::hits, 0}, {0x2c4dd1d30e66bce9ull, Is::caches, 0},
    {0x2c87dd3e3aeb6601ull, Is::hits, 0}, {0x2d4eb230095c958cull, Is::hits, 0}, {0x2f7106b1daf88afeull, Is::tiles, 0}, {0x30316641d5aa49f2ull, Is::caches, 0}, {0x309018dacaf244f9ull, Is::hits, 0},
    {0x30a0798062d52d3bull, Is::caches, 4578}, {0x30afe7f5b7664fc6ull, Is::hits, 0}, {0x30eb448441997931ull, Is::hits, 0}, {0x3384d52d91d40ba8ull, Is::hits, 154}, {0x33c16857486d08bdull, Is::hits, 0},
    {0x33e98510524322caull, Is::hits, 0}, {0x33ec47d057f5c175ull, Is::hits, 0}, {0x34ec70d6b5cc8632ull, Is::probes, 423}, {0x35c301eaa8f4e6ecull, Is::hits, 0}, {0x36674e95704941cfull, Is::hits, 0},
    {0x367d98324d01b97dull, Is::balance, 0}, {0x36d607f89319a581ull, Is::hits, 0}, {0x376cae4c12239c8dull, Is::hits, 0}, {0x37ec0592ffbe2431ull, Is::hits, 0}, {0x380341a56ed6e6ceull, Is::hits, 0},
    {0x382fc7c30585bc4aull, Is::hits, 0}, {0x3839e98f125bbcf9ull, Is::hits, 0}, {0x3a94991a1cb2afd5ull, Is::hits, 0}, {0x3a9bc3b9750b35aeull, Is::hits, 261}, {0x3b0ee3c7c6a46cd9ull, Is::hits, 0},
    {0x3bbf033f8675a519ull, Is::hits, 0}, {0x3c126475693cf47full, Is::climb, 437}, {0x3c7eff6ccd21bee6ull, Is::hits, 0}, {0x3c807c9eb2e922f7ull, Is::hits, 0}, {0x3cc32cbd2bf733c8ull, Is::hits, 0},
    {0x3d522369348bf991ull, Is::hits, 0}, {0x3d9355fb3d954ea7ull, Is::hits, 0}, {0x3dd027e9d4bbe8dbull, Is::caches, 0}, {0x3e5cf050eee0a9edull, Is::hits, 779}, {0x3e6795be76993599ull, Is::hits, 0},
    {0x3ef3d577a6d87acbull, Is::hits, 0}, {0x411f957493c6ae42ull, Is::hits, 0}, {0x412b991a222dac2aull, Is::hits, 0}, {0x42fe818a02747e80ull, Is::hits, 0}, {0x433bb1b7529456f0ull, Is::caches, 0},
    {0x4343e37bd48f2499ull, Is::hits, 0}, {0x446f82a8f5b463a5ull, Is::caches, 0}, {0x45853a4ca3cb3742ull, Is::hits, 0}, {0x45d048e939c14f68ull, Is::hits, 0}, {0x464d0043bc790e2full, Is::hits, 0},
    {0x46d2a0d4ba739773ull, Is::hits, 0}, {0x46e1310f1e5a5b80ull, Is::hits, 0}, {0x46e82f169d877639ull, Is::hits, 0}, {0x47b52c687038e707ull, Is::hits, 0}, {0x4833c8a9ff3edb5eull, Is::hits, 0},
    {0x48553059df07fb9dull, Is::hits, 243}, {0x48b3f3aca39e800bull, Is::caches, 1671}, {0x4955e630809fc506ull, Is::hits, 170}, {0x49b0e44e41d8dc85ull, Is::hits, 0}, {0x49c5001848613251ull, Is::hits, 0},
    {0x49f5b53bfae1cfdaull, Is::hits, 0}, {0x4a739191a279bd46ull, Is::hits, 0}, {0x4bbb83e0b9c1c488ull, Is::caches, 0}, {0x4c1292d48c412b5dull, Is::hits, 0}, {0x4c49f0aaeb289592ull, Is::hits, 0},
    {0x4cdc849718d84e24ull, Is::hits, 0}, {0x4cecaad1160b2e8bull, Is::caches, 0}, {0x50347180dacb7d5eull, Is::caches, 800}, {0x508419c773720f6dull, Is::hits, 473}, {0x50beaa5293c21707ull, Is::hits, 0},
    {0x50d3f8c4555a55ffull, Is::hits, 0}, {0x5121f3a0d0f97f52ull, Is::hits, 221}, {0x5186d5be4247a56full, Is::hits, 0}, {0x5370b0af1e7b5170ull, Is::hits, 0}, {0x54d6c5896ef42c34ull, Is::hits, 0},
    {0x55763c7fefeab184ull, Is::mirrors, 0}, {0x5595c2513a6bb690ull, Is::hits, 108}, {0x55ade7694b285411ull, Is::hits, 0}, {0x55c4a571c4d87809ull, Is::hits, 381}, {0x56aecf58c0032325ull, Is::hits, 0},
    {0x56f34f0e456af906ull, Is::hits, 0}, {0x573ed9aa7ae006a1ull, Is::caches, 0}, {0x586eb7f08866489eull, Is::hits, 0}, {0x58c413c2e00bbf15ull, Is::hits, 0}, {0x5c4506d06f5a2ef5ull, Is::mirrors, 697},
    {0x5cca91de8d0e4df2ull, Is::probes, 0}, {0x5d4ef63c858de7afull, Is::caches, 2139}, {0x5da6e3d1342c2956ull, Is::caches, 0}, {0x5ddae93d3299bd5dull, Is::hits, 0}, {0x5e114f60c21e35b6ull, Is::hits, 0},
    {0x5f5346b0cbdaf940ull, Is::hits, 0}, {0x5faef8ea98bfc788ull, Is::hits, 155}, {0x5ff9db829baf0da7ull, Is::hits, 0}, {0x60e401952f19d703ull, Is::hits, 0}, {0x6164e16456eabb8eull, Is::caches, 1128},
    {0x622844b2cf1beecaull, Is::hits, 0}, {0x628b7460c846712aull, Is::hits, 0}, {0x630bc7d48a0a9d0bull, Is::hits, 0}, {0x63278e5defb153ccull, Is::hits, 0}, {0x634012896b38ad86ull, Is::hits, 0},
    {0x634387b13ced1f08ull, Is::hits, 0}, {0x643b494f1e1bd032ull, Is::hits, 0}, {0x646c201e1a27ad58ull, Is::probes, 0}, {0x647124a83990dbd9ull, Is::hits, 0}, {0x64e25916ae020a1full, Is::probes, 569},
    {0x65d49bf1d4d43c25ull, Is::hits, 0}, {0x65dfeb8f91a148a9ull, Is::hits, 353}, {0x6640e63bbc9571b6ull, Is::caches, 0}, {0x664d5198975c8189ull, Is::hits, 0}, {0x664df300f7009f35ull, Is::hits, 0},
    {0x66ee62818a0ea82cull, Is::hits, 0}, {0x67983554bbaf2603ull, Is::hits, 0}, {0x67ccb4610e8b6145ull, Is::hits, 164}, {0x68a5bdc58255e9d8ull, Is::balance, 0}, {0x6960f9ca3194db5cull, Is::hits, 0},
    {0x69bfc0ee820ad93aull, Is::hits, 235}, {0x69c29c051dfef4e1ull, Is::hits, 154}, {0x6a29c9a8844f8ddfull, Is::hits, 0}, {0x6a2e8bbdb253a60cull, Is::hits, 238}, {0x6ae85ed4c6b4d2adull, Is::mirrors, 0},
    {0x6afaee5b063a2c42ull, Is::hits, 0}, {0x6b2f35f04b2445f6ull, Is::hits, 0}, {0x6b90fb08857b10b8ull, Is::caches, 0}, {0x6b991993b5f39869ull, Is::mirrors, 0}, {0x6ba3c2e5d232e8d4ull, Is::hits, 0},
    {0x6bc6e184eb8af009ull, Is::hits, 159}, {0x6bcaacd19fc21cd1ull, Is::hits, 0}, {0x6bff02611ef3ac4bull, Is::hits, 0}, {0x6c151564079c2a0dull, Is::hits, 0}, {0x6c41d86afa3a179aull, Is::hits, 0},
    {0x6cae61271b204cf8ull, Is::hits, 0}, {0x6cd7647042393318ull, Is::fog, 0}, {0x6d1e444b2c35f7fcull, Is::hits, 0}, {0x6e879398718cb051ull, Is::caches, 0}, {0x6efa034349e89e62ull, Is::hits, 0},
    {0x6f53fdf3353215eaull, Is::hits, 0}, {0x70e0454ec888633eull, Is::hits, 0}, {0x70ff2d95a6a20520ull, Is::mirrors, 0}, {0x711f2975fce65217ull, Is::hits, 0}, {0x712a8a83a440f2dcull, Is::hits, 0},
    {0x71c6b22208a237f3ull, Is::hits, 0}, {0x723436015384db26ull, Is::probes, 795}, {0x73a1e9697750080aull, Is::hits, 241}, {0x73cc7fb409af9585ull, Is::mirrors, 486}, {0x74754cd3a455af6bull, Is::hits, 1008},
    {0x754498a2b65d2d68ull, Is::hits, 0}, {0x760ef7cf2f6d7dc7ull, Is::hits, 0}, {0x76dd7fbd796aaee4ull, Is::hits, 0}, {0x776018996b99a518ull, Is::picture, 0}, {0x7848bf36a0e5fa08ull, Is::hits, 0},
    {0x78e2856cbf484a32ull, Is::hits, 0}, {0x791f7e5d47f5032bull, Is::hits, 0}, {0x79912fd5d5ee3359ull, Is::hits, 0}, {0x79f4f184479c31d1ull, Is::hits, 160}, {0x7a0a61bc3def5fb6ull, Is::mirrors, 0},
    {0x7a784d90aa8cfd01ull, Is::light, 2684}, {0x7b502d5b1786fd7dull, Is::hits, 109}, {0x7b5f8ec5d7f7b0a6ull, Is::hits, 0}, {0x7c0f5c29a8d65855ull, Is::hits, 269}, {0x7c85a05c4fb54d53ull, Is::hits, 0},
    {0x7d7e3ce0424e0942ull, Is::hits, 0}, {0x7da1fb350435691full, Is::hits, 0}, {0x7e9b80b980047ee7ull, Is::caches, 0}, {0x7ee83ce75e468b38ull, Is::caches, 0}, {0x7f541eb4a0a17459ull, Is::hits, 0},
    {0x7f5f3f5ffc77de47ull, Is::hits, 0}, {0x7f8d6b78251921f7ull, Is::hits, 0}, {0x80257c1c9f1544cfull, Is::mirrors, 0}, {0x80ad6ed16936c7d8ull, Is::hits, 0}, {0x8101609cb4d29fcfull, Is::hits, 0},
    {0x820923f0795ab9a3ull, Is::hits, 0}, {0x831febb6f6eb7095ull, Is::hits, 0}, {0x842405351d672f98ull, Is::hits, 0}, {0x8467bc0c79a89b73ull, Is::hits, 0}, {0x85e4756c875504f2ull, Is::hits, 393},
    {0x8657702a530d9b9eull, Is::hits, 0}, {0x8765aaf3edec348dull, Is::hits, 0}, {0x876b6b83c2455c3bull, Is::probes, 665}, {0x886418531b2e00d9ull, Is::hits, 0}, {0x8a65799703abe052ull, Is::hits, 0},
    {0x8a98a71dc4dc6463ull, Is::hits, 0}, {0x8aaff5fc32f2de3dull, Is::caches, 307}, {0x8ad73b3359162906ull, Is::hits, 0}, {0x8b0dd2e1a8da8407ull, Is::hits, 0}, {0x8bf4fcaeab6c4a73ull, Is::caches, 0},
    {0x8de4cf00a89cf859ull, Is::caches, 199}, {0x8f6bdba31bf2ba56ull, Is::hits, 0}, {0x8fb093add426faecull, Is::hits, 0}, {0x8fc87d0cdbee3791ull, Is::hits, 173}, {0x8fe8cc9bc8f6237eull, Is::hits, 0},
    {0x900cf958bf759d26ull, Is::hits, 0}, {0x917d64b8ce563477ull, Is::caches, 1775}, {0x9192c9b292c906dfull, Is::probes, 785}, {0x923b7509678e8e86ull, Is::hits, 0}, {0x9343bd83c73e2ee3ull, Is::caches, 0},
    {0x9410568e6ef08534ull, Is::hits, 136}, {0x951c8d31a024f15full, Is::hits, 223}, {0x96106534bae84212ull, Is::hits, 0}, {0x96fddf3cbc459de1ull, Is::caches, 0}, {0x988bb5cd25e08fd7ull, Is::caches, 3226},
    {0x98e7bdef74f9f100ull, Is::hits, 0}, {0x9a0ce780cace895cull, Is::hits, 0}, {0x9af650dabb84c6a0ull, Is::hits, 0}, {0x9c0336c562a27f63ull, Is::hits, 0}, {0x9c967fd4052473d4ull, Is::hits, 0},
    {0x9cac794cafb4e5ccull, Is::hits, 0}, {0x9cb9d8182740978aull, Is::mirrors, 0}, {0x9d4d37abd58fa247ull, Is::caches, 0}, {0x9d69058dcb9cf495ull, Is::hits, 0}, {0x9e48e5165f6c6d00ull, Is::hits, 0},
    {0x9f6311922f9e9e3bull, Is::hits, 0}, {0x9fd27bd9d6493a6dull, Is::hits, 0}, {0xa054a0099d6c59cfull, Is::hits, 0}, {0xa07608cb5ff50c6aull, Is::hits, 0}, {0xa09b13807dd578b3ull, Is::hits, 0},
    {0xa198b64f3f8c79a8ull, Is::hits, 0}, {0xa1a8b042fecc0a00ull, Is::hits, 0}, {0xa1bd3648e67b2e54ull, Is::probes, 785}, {0xa22e271ca4ae7fa5ull, Is::hits, 0}, {0xa2ec487e46873505ull, Is::hits, 0},
    {0xa4d636585c75533full, Is::caches, 0}, {0xa52f3bb0cbc39674ull, Is::mirrors, 0}, {0xa5305a81e2142228ull, Is::hits, 101}, {0xa5bcfb83edaef593ull, Is::hits, 0}, {0xa614608c652620efull, Is::mirrors, 0},
    {0xa653e76b4c854b8bull, Is::probes, 0}, {0xa668ba89715cbb3full, Is::hits, 0}, {0xa73b5c9de70e0fc7ull, Is::hits, 0}, {0xa98234f336d8c8d7ull, Is::hits, 133}, {0xa9915585e732ab91ull, Is::hits, 157},
    {0xaa0fabbc012a67ebull, Is::hits, 0}, {0xaa54112304b59900ull, Is::hits, 326}, {0xaba09438e85da473ull, Is::hits, 0}, {0xac3c95eaf8189a21ull, Is::hits, 0}, {0xac687eb7bea7caa3ull, Is::hits, 0},
    {0xacbe9a4fab2fb571ull, Is::hits, 0}, {0xace79d803b158857ull, Is::hits, 217}, {0xad39e0d5ba97ee0aull, Is::hits, 231}, {0xad87054fbaee6dd5ull, Is::hits, 0}, {0xae17d6f9ffa52b3aull, Is::hits, 0},
    {0xae7942941c17c9eeull, Is::hits, 0}, {0xae9bb76593b1124aull, Is::hits, 0}, {0xaf0a5cd1bef155dfull, Is::mirrors, 0}, {0xafecc22afdadd932ull, Is::hits, 0}, {0xb03241d4e967b890ull, Is::mirrors, 3734},
    {0xb06a8fc45657e70dull, Is::hits, 419}, {0xb0dd9eeeb7539116ull, Is::hits, 0}, {0xb3426a51baba5ed4ull, Is::hits, 0}, {0xb359e02ed424c874ull, Is::hits, 0}, {0xb3a0b934db4b5deaull, Is::hits, 249},
    {0xb4d380cfc8268741ull, Is::hits, 0}, {0xb514897066d5fd5cull, Is::hits, 0}, {0xb606ed92b7656f43ull, Is::hits, 409}, {0xb64fda7059eb28bfull, Is::water, 0}, {0xb65260b1379bf66eull, Is::hits, 0},
    {0xb8ce943f9a3fd005ull, Is::hits, 0}, {0xb917e10137faa1dcull, Is::hits, 0}, {0xb97ad00b71e9328full, Is::hits, 159}, {0xb9c61fe971e44e82ull, Is::caches, 549}, {0xba35a6633350b980ull, Is::hits, 0},
    {0xba5495a4525d8ee6ull, Is::mirrors, 0}, {0xba63a64704763e8aull, Is::hits, 0}, {0xba78c36843cc93f6ull, Is::mirrors, 0}, {0xba8dbafd9b617e5eull, Is::hits, 0}, {0xbba5c6d46e590bdbull, Is::hits, 0},
    {0xbf16e9eca90ad3c0ull, Is::hits, 0}, {0xbf801ac75ab483c5ull, Is::hits, 117}, {0xbf9b71e50885581aull, Is::mirrors, 0}, {0xbff7e43890538979ull, Is::caches, 0}, {0xc02a5a2e171a924aull, Is::hits, 0},
    {0xc19935c01b0a0bffull, Is::hits, 0}, {0xc28e7dcc469b0438ull, Is::hits, 0}, {0xc2ca9f684e1ef05dull, Is::probes, 1299}, {0xc2daf4662a011eefull, Is::caches, 546}, {0xc328d023a7c410eeull, Is::trees, 85},
    {0xc338cac3c2feab15ull, Is::hits, 0}, {0xc340d3c6eab8e977ull, Is::hits, 0}, {0xc3e37831f684f0beull, Is::mirrors, 0}, {0xc42cc9ba2ffcc5f0ull, Is::hits, 0}, {0xc4c75c0918355ec0ull, Is::hits, 0},
    {0xc55458a70fde5f15ull, Is::hits, 0}, {0xc5622e300cf564a9ull, Is::hits, 0}, {0xc5d130f131b82bc8ull, Is::probes, 0}, {0xc88c757102f0aff8ull, Is::hits, 0}, {0xc8a4ba19399c205dull, Is::probes, 4164},
    {0xc917c796608d58d5ull, Is::caches, 0}, {0xc9e1cee0fceab8a9ull, Is::caches, 0}, {0xca10a68aeed1beecull, Is::hits, 0}, {0xca6e2fcf1f081cb4ull, Is::hits, 250}, {0xcb09db4b8ab62d0aull, Is::tiles, 0},
    {0xccfe01c7f73063f4ull, Is::hits, 0}, {0xcdf4891a1f3df1bfull, Is::probes, 0}, {0xce0de8df1732330eull, Is::caches, 0}, {0xce1408489e7e6b60ull, Is::hits, 0}, {0xcf8f4e23f0ad1b6cull, Is::hits, 182},
    {0xcfc4eabf1d3eb8caull, Is::hits, 0}, {0xd0d10ab3fb588e00ull, Is::hits, 0}, {0xd0ddbe002f5a50b9ull, Is::mirrors, 0}, {0xd0f12f7b42d567a6ull, Is::caches, 0}, {0xd122c5e0df6cc0cbull, Is::caches, 3406},
    {0xd14617316957f3aeull, Is::hits, 1029}, {0xd270ad6c2b6d3145ull, Is::hits, 0}, {0xd33a6b35a6edfd28ull, Is::hits, 0}, {0xd43a24c97d0f5386ull, Is::hits, 0}, {0xd4498c3d7cb7c2aaull, Is::hits, 0},
    {0xd50c325a78270372ull, Is::hits, 0}, {0xd51b15aa3dfd9e1aull, Is::hits, 147}, {0xd557d35a3bbd9431ull, Is::hits, 0}, {0xd5d2e2f6df596e07ull, Is::caches, 1159}, {0xd64027f914641fb1ull, Is::hits, 348},
    {0xd7c638542695a615ull, Is::hits, 1724}, {0xda08caa569d17c03ull, Is::hits, 0}, {0xda5471050682f609ull, Is::hits, 0}, {0xda7e555c3bc3036eull, Is::hits, 0}, {0xdb4d652a36252923ull, Is::caches, 0},
    {0xdb6c3ba1d313ef22ull, Is::hits, 0}, {0xdb9ba958569edb0full, Is::hits, 0}, {0xdbc039539174abbfull, Is::hits, 203}, {0xdbdc8a26f3a07e86ull, Is::hits, 0}, {0xdd3ab7bfae8c4b24ull, Is::hits, 0},
    {0xddbaf6c46ab552faull, Is::hits, 0}, {0xddc489b368287859ull, Is::hits, 0}, {0xddd00eab05123652ull, Is::hits, 231}, {0xddda845ab803e031ull, Is::hits, 0}, {0xde177786c138020cull, Is::caches, 1419},
    {0xde693418da7ce342ull, Is::caches, 0}, {0xdeb428e8be2f0d2aull, Is::hits, 0}, {0xdeb51794b98b4311ull, Is::hits, 0}, {0xdef348b3b52b3754ull, Is::probes, 1359}, {0xdf1e32112214f335ull, Is::hits, 0},
    {0xdf4755cd6e466708ull, Is::mirrors, 350}, {0xe008c0f56ecfcb8full, Is::hits, 0}, {0xe19bfdc2849672c7ull, Is::hits, 0}, {0xe1bbd191a18c39f8ull, Is::hits, 0}, {0xe1d96b3fd50dfffaull, Is::caches, 0},
    {0xe39311f6fa5720a9ull, Is::hits, 0}, {0xe417e9aded81c64aull, Is::caches, 0}, {0xe49d686ad6d16c53ull, Is::hits, 173}, {0xe6b83c6d55d005c5ull, Is::hits, 0}, {0xe6f6852e01dcfb0eull, Is::caches, 0},
    {0xe730777181fcc191ull, Is::hits, 0}, {0xe95d49b4ed643f49ull, Is::hits, 750}, {0xea6d877883c7a768ull, Is::hits, 390}, {0xebacebc4b198cb8bull, Is::glass, 1838}, {0xebb10fae16b80d96ull, Is::hits, 0},
    {0xebd3df601a33063full, Is::mirrors, 0}, {0xebe76b5677ffc0bbull, Is::hits, 0}, {0xec201c8efc3d2e59ull, Is::hits, 0}, {0xed55bd759b7c3947ull, Is::caches, 0}, {0xed8e1188e5a08f34ull, Is::hits, 0},
    {0xed98201b30719bcfull, Is::hits, 193}, {0xee23ba38f00f3d6cull, Is::hits, 0}, {0xee65215ef4691cd1ull, Is::hits, 0}, {0xee81a2aea5b081a3ull, Is::hits, 245}, {0xeea3ff87e5fa6427ull, Is::mirrors, 330},
    {0xeeaf3bd9b8bdf943ull, Is::hits, 0}, {0xeebc5bda037f65ccull, Is::hits, 0}, {0xef884dfa1d43634eull, Is::hits, 0}, {0xeff4b2187a898bc5ull, Is::hits, 0}, {0xefffbd10179678d9ull, Is::hits, 0},
    {0xf054f72a47371d95ull, Is::hits, 0}, {0xf063fa0f845c5210ull, Is::hits, 0}, {0xf1254e920ddd4658ull, Is::hits, 262}, {0xf20855504f0a3e0cull, Is::hits, 241}, {0xf351b6fa8500aa2aull, Is::caches, 0},
    {0xf36a6249d0131fa9ull, Is::hits, 223}, {0xf4335f7c4a8c7cceull, Is::hits, 0}, {0xf44d6936dc2c9572ull, Is::caches, 0}, {0xf5286a2efb708314ull, Is::hits, 0}, {0xf59cab529e8bc3faull, Is::hits, 0},
    {0xf5b12aa01f5177cbull, Is::hits, 0}, {0xf5f143c102a59ff0ull, Is::caches, 0}, {0xf629a0b0fbc071c7ull, Is::trees, 113}, {0xf7c81826cc148953ull, Is::hits, 0}, {0xf8b3a52357a24e4eull, Is::hits, 0},
    {0xfa41453c9eb5dfd3ull, Is::hits, 0}, {0xfab407aa688ebab1ull, Is::hits, 0}, {0xfb43130f76201114ull, Is::hits, 0}, {0xfbf1cb8c5a739d0full, Is::hits, 0}, {0xfcdd6c36d7cc7bf3ull, Is::hits, 352},
    {0xfd7158eba5f9ab2dull, Is::hits, 0}, {0xfd8e1a550e4b1ad9ull, Is::caches, 0}, {0xfe96264e05f7a8b4ull, Is::hits, 0}, {0xfeb197470c7eb5d5ull, Is::hits, 0}, {0xfee62a151d7faa14ull, Is::hits, 0},
    {0xff3e3bde61f6ec46ull, Is::hits, 294},
};
constexpr bool sorted() {
  for (size_t k = 1; k < std::size(kPrograms); ++k) if (kPrograms[k - 1].key >= kPrograms[k].key) return false;
  return true;
}
static_assert(sorted());
// (2026-12-28, later) Materials of what rays meet that the first list has not got: the story shows them behind the first cafe. Known by the table they read (T/.py): of the 1,366 programs in the store these, the 363 above
// and no other have it (two of them, 4d0d09d4 and b448c48f, by the five places they write and the way their texts end: as 376cae4c above; they had run for nothing). 99 of the 104 programs that "did not run" in a long session are here: large ones (up to 28,000 instructions), waiting for a compiled form that this setting has no use for.
inline constexpr uint64_t kLater[] = {
    0x015c6a2ae464da4dull, 0x02e2475c21655443ull, 0x037ded4bc5b0c756ull, 0x04f2ed3c2293d545ull, 0x05c63f2c2fa3c30cull, 0x080e1971b61a7965ull, 0x09d2b817c9baee67ull, 0x0aea4611173f6f9dull,
    0x0f38cab5c366e29full, 0x136da003f7158766ull, 0x14529368096d8e14ull, 0x150dcd7ddae18550ull, 0x153295a3d8170bd0ull, 0x15f258bae989f181ull, 0x18b6c0dbd55e87acull, 0x18cb1b7969f4bbe1ull,
    0x1b638e27ff12bed7ull, 0x1ba90d53a6b60323ull, 0x1ce1276ecdf8f545ull, 0x1e2bb991ae748ef4ull, 0x1f524d6c630ae0ccull, 0x21b7c9ffe44afefdull, 0x2281f16313e02fc5ull, 0x232496b67322e866ull,
    0x2621dbd1aabb353dull, 0x263e962ad26f8570ull, 0x268c92531e190de7ull, 0x2700802b3098ab63ull, 0x30baf408f7649d75ull, 0x36f65dd497a79114ull, 0x3a21f5df629e4972ull, 0x3e78125108120e0cull,
    0x3f9ba861071f04daull, 0x407178466f88c154ull, 0x4440edcd558b6242ull, 0x471869dc10a1ea4bull, 0x47d36b737614f72eull, 0x495144b9794c6a93ull, 0x4a4827269097ecccull, 0x4b95f87e50df09d6ull,
    0x4bcaa662baff0c5bull, 0x4bcbb1bd58bdea74ull, 0x4d0d09d42060f27cull, 0x4e25d1d508047792ull, 0x513b43fd16b097e3ull, 0x5143912bd90f8138ull, 0x523409f78010e3f4ull, 0x523b3f4d299d5626ull,
    0x546ef799abfc52a5ull, 0x58e5a2835283e784ull, 0x59741d592858979eull, 0x59806b61118325f7ull, 0x607c18fbd2ff2826ull, 0x621c7b3386a27fceull, 0x63c75b062fd4eb03ull, 0x6588c4f688fa741bull,
    0x6aa78f9ee9f9a3e1ull, 0x6aba0393952b6c97ull, 0x6bf4ba14ec24ede0ull, 0x6d3ad4eeb1aeae00ull, 0x71e16a55a22d4d3eull, 0x72a5cdd3cb30dc31ull, 0x76120921b269a7d3ull, 0x7892788d54428065ull,
    0x7e3b25da6ff69e51ull, 0x802fb63ee97e11fcull, 0x80ae005a386d3539ull, 0x811cb81f9028d91bull, 0x81d1c5f24304c656ull, 0x84e1527f6dc8c9e6ull, 0x86ab8292cdb545e9ull, 0x8740c628720394f9ull,
    0x87c3ab57b31b5c05ull, 0x8cacd600dba94248ull, 0x8e187cc7ae2d426cull, 0x8e1e833bc50a2966ull, 0x910afeb151a26bc5ull, 0x91ed7590d7682291ull, 0x9497cbb458574e7aull, 0x9894bb6d2708254full,
    0x9896bd977cc4415bull, 0x98c45b9a31b12e6cull, 0x99da69bbfa91632eull, 0x9a4961431d8485b7ull, 0x9c9210b6d3bf71e5ull, 0xa0997bbf12f17a77ull, 0xa245541586faa46full, 0xa5261439e921f983ull,
    0xa77c12e11e872547ull, 0xaae449876984496cull, 0xacfbb2edd0a13d34ull, 0xad3cbb9fa4a6dd00ull, 0xaf9380fb31cd442cull, 0xafba40c475881e93ull, 0xaff06d9bf797ee8eull, 0xb01cf6d542a198e1ull,
    0xb448c48f9a643c1cull, 0xb58382fff6c3ddf7ull, 0xb5af3e42e231a460ull, 0xb8759df91d2136adull, 0xbb9c3ad445bc08a6ull, 0xbd668e7302823bd7ull, 0xbdf87b96b2047009ull, 0xbf02777a7371ce03ull,
    0xc0587d67deadedf0ull, 0xc15b1873fa3bb39eull, 0xc190df7ff8dabdacull, 0xc19de09ff0064245ull, 0xcaaa63c7d70dc0e4ull, 0xcb998cbe6a24bf21ull, 0xcdc9e5ac25e96498ull, 0xd614b3b2a25ddb7bull,
    0xd8672b1d8bd4c3c9ull, 0xd875df1de5c7751cull, 0xd9f9fbce0d6fe662ull, 0xdb725fb75b638fafull, 0xdddf5219b3eaed49ull, 0xdf6b4a5a9c23da58ull, 0xdfe0e7afd8ab993bull, 0xe24b2253e443e73dull,
    0xe278e843433e8ceeull, 0xe426372ff3febb1cull, 0xe6b14878782ff898ull, 0xe85335104f395c11ull, 0xeb42b67434c2c2ceull, 0xee8810211e635238ull, 0xeff012e506c9a741ull, 0xf1bccdd6e8e9cf26ull,
    0xf3a3b4c02ecb8e6cull, 0xf547e2b88d71e01dull, 0xf6034da611e3e615ull, 0xf66c8cc6a53e934aull, 0xf76de702dedcdb27ull, 0xf955fbb2099c6b11ull, 0xf9dbcc51ceddf279ull, 0xfa36b784e22efa9eull,
    0xfcd02ca2be0fdc36ull, 0xfdfc40967c92056full, 0xff282f8cad1b5607ull,
};
constexpr bool later_sorted() {
  for (size_t k = 1; k < std::size(kLater); ++k) if (kLater[k - 1] >= kLater[k]) return false;
  return true;
}
static_assert(later_sorted());
inline const One* find_later(uint64_t key) {
  static constexpr One one{0, Is::hits, 0};
  return key && std::binary_search(std::begin(kLater), std::end(kLater), key) ? &one : nullptr;
}
constexpr uint64_t kSeaTiles = 0xcb09db4b8ab62d0aull, kGlassTiles = 0x2412b2b35d0adbcfull, kNoTiles = 0x2f7106b1daf88afeull;  // of Is::tiles: marks water, marks glass, clears
inline constexpr bool runs(Is k) { return k == Is::none || k == Is::picture || k == Is::balance || k == Is::climb || k == Is::trees || k == Is::tiles; }  // (climb and trees: some of them)
constexpr size_t left_out(bool sea_tiles, bool later) {  // how many programs, by the two switches
  return (later ? std::size(kLater) : 0) +
         size_t(std::count_if(std::begin(kPrograms), std::end(kPrograms), [&](const One& o) { return o.is == Is::tiles ? !sea_tiles : o.is != Is::picture && o.is != Is::balance && o.is != Is::climb; }));
}
inline const One* find(uint64_t key) {
  const One* const at = std::lower_bound(std::begin(kPrograms), std::end(kPrograms), key, [](const One& a, uint64_t k) { return a.key < k; });
  return at != std::end(kPrograms) && at->key == key ? at : nullptr;
}
inline uint64_t key_of(std::string_view hex) {  // of its first 16 digits; 0: these are none
  uint64_t k = 0;
  if (hex.size() < 16) return 0;
  for (const char c : hex.substr(0, 16)) {
    const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (v < 0) return 0;
    k = k << 4 | uint64_t(v);
  }
  return k;
}
template <class Value>
bool asked(const Value& value) {  // `value(name)`: what the environment says, null: nothing
  const char *own = value("GDK_PLAY_NO_RAYS"), *all = value("GDK_PLAY_MODE");
  if (own && *own) return *own != '0';
  return all && *all && *all != '0';
}
template <class Value>
bool part_asked(const Value& value, const char* name) {  // (2026-12-28) a part of it, on unless it is 0
  const char* v = value(name);
  return !(v && *v == '0');
}
// The trees of whole scenes, by the views the title makes of them: nobody walks them now, so they need not be finished.
struct Tops {
  std::mutex lock;
  std::vector<uint64_t> at;  // sorted
  void note(uint64_t a) {
    std::lock_guard g(lock);
    if (const auto it = std::lower_bound(at.begin(), at.end(), a); (it == at.end() || *it != a) && at.size() < 4096) at.insert(it, a);
  }
  bool has(uint64_t a) {
    std::lock_guard g(lock);
    return std::binary_search(at.begin(), at.end(), a);
  }
};
inline Tops& tops() { static Tops t; return t; }

struct Push {  // as `Push` below
  float across[4], up[4], ahead[4];  // from the camera to a place at depth 1: ahead + across * x + up * y (x, y: -1 .. 1); w: near, rest, far (depth = near / (rest - number in the depth buffer))
  uint32_t size[2];
  float inv[2];
  float amount, mirror, least, angle;  // of the light, of what is mirrored, never less than this; the angle a cell of 32 x 32 pixels is seen under, at distance 1
  uint32_t now_at, was_at, flags;     // where the exposure stands in its binding, in words; flags: below
  float outside;                      // (2026-12-28) 0: the camera stands in a room, or nobody knows; 1: outside
};
static_assert(sizeof(Push) == 96);
constexpr uint32_t kNewScene = 1, kNoPicture = 2;
constexpr uint32_t kHead = 256, kMostCoarse = 64 * 36, kMostFine = 128 * 72;
constexpr uint32_t kFieldBytes = kHead + kMostCoarse * 16 + kMostFine * 64;
// What the title's constants of a view come to (the floats 0 .. 20 of them); false: these are none.
inline bool view_of(const float* b, Push& p) {
  for (int k = 0; k < 21; ++k) if (!std::isfinite(b[k]) && k != 14) return false;
  const float W = b[17], H = b[18];
  if (!(W >= 64 && W <= 2048 && H >= 64 && H <= 1152) || std::abs(b[19] * W - 1) > 0.01f || std::abs(b[20] * H - 1) > 0.01f) return false;
  if (!(b[0] > 0.001f && b[0] < 20 && b[1] > 0.001f && b[1] < 20) || !(std::abs(b[2]) > 1e-5f && std::abs(b[2]) < 100)) return false;
  for (int k = 0; k < 3; ++k) p.across[k] = b[4 + 3 * k], p.up[k] = b[5 + 3 * k], p.ahead[k] = b[6 + 3 * k];
  const float l = p.ahead[0] * p.ahead[0] + p.ahead[1] * p.ahead[1] + p.ahead[2] * p.ahead[2];
  if (!(l > 0.5f && l < 2)) return false;  // (what the camera looks along)
  p.across[3] = b[2], p.up[3] = b[3] + 1, p.ahead[3] = std::isfinite(b[14]) && b[14] > 1 ? std::min(b[14], 4000.0f) : 4000.0f;
  p.size[0] = uint32_t(W), p.size[1] = uint32_t(H), p.inv[0] = 1 / W, p.inv[1] = 1 / H;
  p.angle = 4 * b[0] * b[1] * 32 / W * 32 / H;
  return true;
}
// (2026-12-28) What the title's program for the white of the picture is told about the camera's place (its own constants, the words from 0x8c and from 0xc0): the sky counts for it where it stands in no room.
inline bool stands_outside(uint32_t stage, uint32_t inside, uint32_t room, bool& known) {
  known = stage != 0;  // (its first call only adds up the picture: the two words are something else there)
  return known && !inside && (!room || room == 0x1FFF);
}
inline float opened(float was, bool outside, bool cut) { return cut ? float(outside) : std::clamp(was + (outside ? 0.125f : -0.125f), 0.0f, 1.0f); }  // through a door in eight pictures
inline bool new_scene(const Push& was, const Push& is) {  // another shot: the camera looks elsewhere, or through another lens
  float d = 0, a = 0, b = 0, ua = 0, ub = 0;
  for (int k = 0; k < 3; ++k) d += was.ahead[k] * is.ahead[k], a += was.ahead[k] * was.ahead[k], b += is.ahead[k] * is.ahead[k], ua += was.up[k] * was.up[k], ub += is.up[k] * is.up[k];
  return !(d > 0.94f * std::sqrt(a * b)) || !(ub > 0.8f * ua && ub < 1.25f * ua);
}

inline constexpr char kText[] = R"(
struct Push { float4 across, up, ahead; uint2 size; float2 inv; float amount, mirror, least, angle; uint now_at, was_at, flags; float outside; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> picture;
[[vk::binding(1, 0)]] Texture2D<float4> depth;
[[vk::binding(2, 0)]] Texture2D<float4> motion;
[[vk::binding(3, 0)]] Texture2D<float4> normals;
[[vk::binding(4, 0)]] Texture2D<float4> shade;
[[vk::binding(5, 0)]] [[vk::image_format("unknown")]] RWTexture2D<uint> light;
[[vk::binding(6, 0)]] [[vk::image_format("unknown")]] RWTexture2D<uint> behind;
[[vk::binding(7, 0)]] [[vk::image_format("unknown")]] RWTexture2D<uint> mirrored;
[[vk::binding(8, 0)]] RWByteAddressBuffer field;
[[vk::binding(9, 0)]] RWByteAddressBuffer now;
[[vk::binding(10, 0)]] RWByteAddressBuffer was;
[[vk::binding(11, 0)]] SamplerState smooth;
[[vk::binding(12, 0)]] [[vk::image_format("unknown")]] RWTexture3D<float4> haze;
[[vk::binding(13, 0)]] [[vk::image_format("unknown")]] RWTexture3D<float4> haze_way;
[[vk::binding(14, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float> free_way;
[[vk::binding(15, 0)]] Texture2DArray<float4> skies;  // the light of the sky on the map; or the sky around the camera
[[vk::binding(16, 0)]] Texture2D<float4> sea_depth;
[[vk::binding(17, 0)]] Texture2D<uint4> panes;

static const uint kSources = 256, kPlaces = 256 + 64 * 36 * 16;
uint2 coarse() { return (P.size + 31) / 32; }
uint2 fine() { return (P.size + 15) / 16; }
float lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float far_of(float d) { return d > 0.0 ? min(P.across.w / (P.up.w - d), P.ahead.w) : P.ahead.w; }  // (0: the sky)
float3 way(float2 uv) { return P.ahead.xyz + P.across.xyz * (2.0 * uv.x - 1.0) + P.up.xyz * (1.0 - 2.0 * uv.y); }
// from the last picture's exposure to this one's
float moved() {
  const float k = asfloat(was.Load(P.was_at * 4)) * asfloat(now.Load(P.now_at * 4 + 4));
  return k > 0.001 && k < 1000.0 ? k : 1.0;
}
uint pack(float3 c) {  // three numbers of nine bits with one exponent
  c = clamp(c, 0.0, 65408.0);
  const float m = max(c.r, max(c.g, c.b));
  int e = max(-16, int(floor(log2(max(m, 1e-9))))) + 16;
  float s = exp2(float(24 - e));
  if (uint(m * s + 0.5) == 512) ++e, s *= 0.5;
  const uint3 v = min(uint3(c * s + 0.5), 511u);
  return v.r | v.g << 9 | v.b << 18 | uint(clamp(e, 0, 31)) << 27;
}

// 1: the last picture and this one's depth, small: a patch for each 32 x 32 pixels
groupshared float4 g_tap[64];
[numthreads(8, 8, 1)] void cells(uint2 id : SV_DispatchThreadID, uint2 cell : SV_GroupID, uint place : SV_GroupIndex) {
  const int2 at = min(int2(id * 4 + 2), int2(P.size) - 1);
  const float2 uv = (float2(at) + 0.5) * P.inv;
  float2 by = (P.flags & 1) ? 0.0 : motion.Load(int3(at, 0)).xy * P.inv;
  if (!all(abs(by) < 0.5)) by = 0.0;
  float3 c = clamp(picture.SampleLevel(smooth, uv + by, 0).rgb, 0.0, 65504.0);
  if (!all(c >= 0.0)) c = 0.0;  // (not a number)
  g_tap[place] = float4(c, log2(far_of(depth.Load(int3(at, 0)).x)));
  GroupMemoryBarrierWithGroupSync();
  if (place) return;
  float mid = 0.0, z = 0.0, weight = 0.0;
  uint k;
  for (k = 0; k < 64; ++k) mid += log2(max(lum(g_tap[k].rgb), 1e-7));
  const float usual = asfloat(field.Load(16));  // the last picture's own: a patch that is half a neon sign counts by its wall
  mid = 0.125 / ((P.flags & 1) || !(usual > 1e-7 && usual < 1e5) ? exp2(mid / 64.0) : usual);
  float3 sum = 0.0;
  for (k = 0; k < 64; ++k) {  // a lamp or the sun in the picture is a light of the title's already: a few glaring points do not count for their patch
    const float w = 1.0 / (1.0 + lum(g_tap[k].rgb) * mid);
    sum += g_tap[k].rgb * w, weight += w, z += g_tap[k].w;
  }
  sum *= moved() / weight;
  if (P.flags & 1) sum = lerp(sum, lum(sum), 0.5) * 0.6;  // another shot: the last picture knows how bright it is, hardly more
  if (P.flags & 2) sum = 0.0;
  field.Store4(kSources + (cell.y * coarse().x + cell.x) * 16, asuint(float4(sum, z / 64.0)));
}

// 2: for each 16 x 16 pixels, what comes there from all patches, by direction
[numthreads(8, 8, 1)] void places(uint2 id : SV_DispatchThreadID) {
  const uint2 n = fine(), m = coarse();
  if (any(id >= n)) return;
  const float2 uv = min((float2(id) + 0.5) * 16.0 * P.inv, 1.0);
  const float mine = far_of(depth.Load(int3(min(id * 16 + 8, P.size - 1), 0)).x);
  const float3 here = way(uv) * mine;
  float4 sum = 0.0, x = 0.0, y = 0.0, z = 0.0;  // rgb and weight; each times the direction
  float3 all_of = 0.0;
  float roof = 0.0;  // how much of the sphere things above this place cover
  for (uint j = 0; j < m.y; ++j)
    for (uint i = 0; i < m.x; ++i) {
      const float4 s = asfloat(field.Load4(kSources + (j * m.x + i) * 16));
      const float far = exp2(s.w), a = P.angle * far * far;
      const float3 to = way(min((float2(i, j) + 0.5) * 32.0 * P.inv, 1.0)) * far - here;
      const float d2 = dot(to, to), w = a / (d2 + a);
      const float3 d = to * rsqrt(d2 + 0.05 * a + 1e-6);
      const float4 l = float4(s.rgb, 1.0) * w;
      sum += l, x += l * d.x, y += l * d.y, z += l * d.z, all_of += s.rgb;
      if (d.z > 0.2 && far < 0.7 * P.ahead.w) roof += w;
    }
  all_of /= float(m.x * m.y);
  sum += float4(all_of, 1.0) * 0.2;  // a little of the whole picture from everywhere
  if (P.outside > 0.0) {  // the sky, for what no patch covers: it is no part of the picture, so what it lights cannot run up. The darker it is against what is around, the less it counts: lamps light a street at night
    const float4 c = asfloat(field.Load4(32));
    const float w = 6.0 * P.outside * max(1.0 - 0.3 * roof, 0.3) * c.w / (c.w + lum(sum.rgb) / sum.w + 1e-9);
    sum += float4(c.rgb, 1.0) * w;
    x.rgb += asfloat(field.Load3(48)) * w, y.rgb += asfloat(field.Load3(64)) * w, z.rgb += asfloat(field.Load3(80)) * w;
  }
  const float k = 1.0 / sum.w;
  const uint at = kPlaces + (id.y * n.x + id.x) * 64;
  float4 r0 = float4(sum.rgb * k, log2(mine)), r1 = x * k, r2 = y * k, r3 = z * k;
  if (!(P.flags & 3)) {  // half of it from the picture before, where that showed the same distance: what flickers in the picture does not in its light
    const float4 q0 = asfloat(field.Load4(at)), q1 = asfloat(field.Load4(at + 16)), q2 = asfloat(field.Load4(at + 32)), q3 = asfloat(field.Load4(at + 48));
    const float dz = q0.w - r0.w, t = 0.5 / (1.0 + 16.0 * dz * dz), e = moved();
    if (all(abs(q0) < 1e6) && all(abs(q1) < 1e6) && all(abs(q2) < 1e6) && all(abs(q3) < 1e6)) {
      r0.rgb = lerp(r0.rgb, q0.rgb * e, t), r1 = lerp(r1, q1 * float4(e, e, e, 1.0), t), r2 = lerp(r2, q2 * float4(e, e, e, 1.0), t), r3 = lerp(r3, q3 * float4(e, e, e, 1.0), t);
    }
  }
  field.Store4(at, asuint(r0)), field.Store4(at + 16, asuint(r1)), field.Store4(at + 32, asuint(r2)), field.Store4(at + 48, asuint(r3));
  if (any(id)) return;
  float mid = 0.0;
  for (uint k2 = 0; k2 < m.x * m.y; ++k2) mid += log2(max(lum(asfloat(field.Load3(kSources + k2 * 16))), 1e-7));
  field.Store4(0, asuint(float4(all_of, 1.0))), field.Store(16, asuint(exp2(mid / float(m.x * m.y))));
}

// 3: each pixel
groupshared float4 g_near[4][4];
float3 from(float4 r[4], float3 n) {
  const float w = 1.0 + 0.9 * dot(n, float3(r[1].w, r[2].w, r[3].w));
  return max(r[0].rgb + 0.9 * (r[1].rgb * n.x + r[2].rgb * n.y + r[3].rgb * n.z), 0.0) / max(w, 0.05);
}
[numthreads(8, 8, 1)] void pixels(uint2 id : SV_DispatchThreadID, uint2 group : SV_GroupID, uint place : SV_GroupIndex) {
  const int2 n = int2(fine()), base = (int2(group) - 1) >> 1;  // the four places around these 8 x 8 pixels
  if (place < 16) {
    const int2 q = clamp(base + int2((place >> 2) & 1, place >> 3), 0, n - 1);
    g_near[place >> 2][place & 3] = asfloat(field.Load4(kPlaces + uint(q.y * n.x + q.x) * 64 + (place & 3) * 16));
  }
  GroupMemoryBarrierWithGroupSync();
  if (any(id >= P.size)) return;
  const float d = depth.Load(int3(id, 0)).x;
  if (!(d > 0.0)) { light[id] = 0, behind[id] = 0, mirrored[id] = 0; return; }
  const float mine = far_of(d), l = log2(mine);
  const uint3 b = uint3(normals.Load(int3(id, 0)).rgb * 255.0 + 0.5);  // two numbers of twelve bits: the sides of an octahedron
  const uint both = b.x | b.y << 8 | b.z << 16;
  float3 s = float3(float2(both & 4095, both >> 12) / 2047.5 - 1.0, 0.0);
  s.z = 1.0 - abs(s.x) - abs(s.y);
  const float fold = max(-s.z, 0.0);
  s.xy += select(s.xy >= 0.0, -fold, fold);
  s = normalize(s);
  const float2 f = (float2(id) + 0.5) / 16.0 - 0.5 - float2(base);
  float4 r[4] = {(float4)0, (float4)0, (float4)0, (float4)0};
  float weight = 0.0;
  for (uint k = 0; k < 4; ++k) {
    const float dz = g_near[k][0].w - l;
    const float w = (((k & 1) ? f.x : 1.0 - f.x) * ((k >> 1) ? f.y : 1.0 - f.y) + 0.001) / (1.0 + 16.0 * dz * dz);
    r[0] += g_near[k][0] * w, r[1] += g_near[k][1] * w, r[2] += g_near[k][2] * w, r[3] += g_near[k][3] * w, weight += w;
  }
  for (uint j = 0; j < 4; ++j) r[j] /= weight;
  const float3 bent = shade.Load(int3(id, 0)).xyz * 2.0 - 1.0;
  const float open = min(length(bent), 1.0);  // the title's own shade: how much of the half sphere is free
  const float3 v = normalize(way((float2(id) + 0.5) * P.inv));
  light[id] = pack(from(r, s) * (P.amount * open) + P.least);
  behind[id] = pack(from(r, -s) * (0.55 * P.amount * open) + P.least);  // (half of what comes there goes through, as in the recorded pictures)
  mirrored[id] = pack(from(r, reflect(v, s)) * (P.mirror * open) + P.least);
}

)"  // (a text of the compiler's may have 16,380 letters at most)
R"(// (2026-12-28) the light of the sky where the camera stands, in this picture's exposure: its mean, and what it has more from one side, so that `from` comes to the light on a surface (0.2821 and 0.3257 of the
// title's numbers, by the cosine; the second here only to 7 tenths, for the title has five numbers more for what it would leave too yellow below). The title keeps an eighth of it. The numbers: 0 r g b, x of r; y r g b, x of g; z r g b, x of b
float unit_of() { const float4 e = asfloat(now.Load4(P.now_at * 4)); return e.y * (e.z > 0.5 && e.z < 64.0 ? e.z : 8.0); }
[numthreads(1, 1, 1)] void sky() {
  float4 l[3];
  for (uint k = 0; k < 3; ++k) {
    l[k] = skies.SampleLevel(smooth, float3(P.across.xy, float(k)), 0);
    if (!all(abs(l[k]) < 60000.0)) l[k] = 0.0;
  }
  const float3 most = max(l[0].rgb, 0.0) * 1.732, c = most * (0.2821 / 1.732) * unit_of();
  field.Store4(32, asuint(float4(c, lum(c))));
  field.Store3(48, asuint(clamp(float3(l[0].a, l[1].a, l[2].a), -most, most) * (0.2533 * unit_of())));
  field.Store3(64, asuint(clamp(l[1].rgb, -most, most) * (0.2533 * unit_of())));
  field.Store3(80, asuint(clamp(l[2].rgb, -most, most) * (0.2533 * unit_of())));
}
// the sky around the camera, by direction
float3 sky_at(float3 r) {
  const float3 a = abs(r);
  float3 c;  // across, down, the face
  float m = a.z;
  if (a.x >= a.y && a.x >= a.z) m = a.x, c = r.x >= 0.0 ? float3(-r.z, -r.y, 0.0) : float3(r.z, -r.y, 1.0);
  else if (a.y >= a.z) m = a.y, c = r.y >= 0.0 ? float3(r.x, r.z, 2.0) : float3(r.x, -r.z, 3.0);
  else c = r.z >= 0.0 ? float3(r.x, -r.y, 4.0) : float3(-r.x, -r.y, 5.0);
  const float3 s = skies.SampleLevel(smooth, float3(clamp(c.xy / max(m, 1e-6) * 0.5 + 0.5, 0.004, 0.996), c.z), 0).rgb;
  return all(s >= 0.0) && all(s < 65000.0) ? s * unit_of() : 0.0;
}
// what the picture shows along a ray: fourteen steps, each half as long again; w: how much that counts
float4 along(float3 at, float3 r, float far, float shift) {
  const float3 a = cross(P.across.xyz, P.up.xyz), b = cross(P.up.xyz, P.ahead.xyz), c = cross(P.ahead.xyz, P.across.xyz);
  const float one = 1.0 / dot(P.ahead.xyz, a);
  float t = (0.04 * far + 0.1) * (1.0 + 0.45 * shift);
  for (uint k = 0; k < 14; ++k, t *= 1.45) {
    const float3 p = at + r * t;
    const float d = dot(p, a) * one;
    if (!(d > 0.05)) break;
    const float2 on = float2(dot(p, b), dot(p, c)) * one / d;
    const float rim = 1.0 - max(abs(on.x), abs(on.y));
    if (!(rim > 0.0)) break;
    const float2 uv = float2(0.5 + 0.5 * on.x, 0.5 - 0.5 * on.y);
    const float z = depth.Load(int3(min(uint2(uv * float2(P.size)), P.size - 1), 0)).x;
    const float q = far_of(z);
    if (z > 0.0 && q < d && d - q < 0.5 * t + 0.2) {
      const float3 s = picture.SampleLevel(smooth, uv, 0).rgb;
      return all(s >= 0.0) && all(s < 65000.0) ? float4(s, saturate(rim * 8.0)) : 0.0;
    }
  }
  return 0.0;
}
float3 side_of(uint both) {  // two numbers of twelve bits: the sides of an octahedron
  float3 s = float3(float2(both & 4095, (both >> 12) & 4095) / 2047.5 - 1.0, 0.0);
  s.z = 1.0 - abs(s.x) - abs(s.y);
  const float fold = max(-s.z, 0.0);
  s.xy += select(s.xy >= 0.0, -fold, fold);
  return normalize(s);
}
float shift_of(uint2 id) { return frac(52.9829189 * frac(dot(float2(id), float2(0.06711056, 0.00583715)))); }
// what the sea mirrors (how much of it a flat look gets back is the title's own business: its tiles of the sea multiply by that); one ray for 2 x 2 pixels, the sky for each
[numthreads(8, 8, 1)] void sea(uint2 id : SV_DispatchThreadID) {
  const uint2 at = id * 2;
  if (any(at >= P.size)) return;
  float d[4];
  uint k, which = 4;
  for (k = 0; k < 4; ++k) {
    d[k] = sea_depth.Load(int3(min(at + uint2(k & 1, k >> 1), P.size - 1), 0)).x;
    if (d[k] > 0.0 && which == 4) which = k;
  }
  float4 hit = 0.0;
  float3 r[4] = {(float3)0, (float3)0, (float3)0, (float3)0};
  for (k = 0; k < 4 && which < 4; ++k) {
    const uint2 p = min(at + uint2(k & 1, k >> 1), P.size - 1);
    const float3 way_to = way((float2(p) + 0.5) * P.inv), v = normalize(way_to);
    const uint3 b = uint3(normals.Load(int3(p, 0)).rgb * 255.0 + 0.5);
    r[k] = reflect(v, side_of(b.x | b.y << 8 | b.z << 16));
    r[k].z = max(abs(r[k].z), 0.01);  // the back of a wave: nothing below the water is seen in it
    r[k] = normalize(r[k]);
    if (k == which) hit = along(way_to * far_of(d[k]), r[k], far_of(d[k]), shift_of(id));
  }
  for (k = 0; k < 4; ++k) light[min(at + uint2(k & 1, k >> 1), P.size - 1)] = d[k] > 0.0 ? pack(lerp(sky_at(r[k]), hit.rgb, hit.w)) : 0;
}
// what glass and water mirror
float3 around(float2 uv) {
  const int2 n = int2(fine());
  const float2 p = uv * float2(P.size) / 16.0 - 0.5;
  const int2 q = int2(floor(p));
  const float2 f = p - floor(p);
  float3 c = 0.0;
  for (int k = 0; k < 4; ++k) {
    const int2 o = int2(k & 1, k >> 1), a = clamp(q + o, 0, n - 1);
    c += asfloat(field.Load3(kPlaces + uint(a.y * n.x + a.x) * 64)) * ((o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y));
  }
  return all(c >= 0.0) && all(c < 65504.0) ? c : 0.0;
}
[numthreads(8, 8, 1)] void glass(uint2 id : SV_DispatchThreadID) {
  if (all(id < P.size)) light[id] = pack(around((float2(id) + 0.5) * P.inv) * P.mirror + P.least);
}
[numthreads(8, 8, 1)] void pane(uint2 id : SV_DispatchThreadID) {  // (2026-12-28) the same outside: the sky by direction, and what stands around
  if (any(id >= P.size)) return;
  const float2 uv = (float2(id) + 0.5) * P.inv;
  float3 c = around(uv) * P.mirror + P.least;
  const uint2 is = panes.Load(int3(id, 0)).xy;  // which way it faces; its depth
  const float d = asfloat(is.y);
  if (d > 0.0 && d <= 1.0) {
    const float3 way_to = way(uv), v = normalize(way_to), n = side_of(is.x), r = reflect(v, dot(n, v) > 0.0 ? -n : n);
    const float4 hit = along(way_to * far_of(d), r, far_of(d), shift_of(id));
    c = lerp(c, lerp(sky_at(r), hit.rgb, hit.w), P.outside);
  }
  light[id] = pack(c);
}
// the light in the air: near the camera that of the whole picture, far away that of its part of it; 3.545: the title keeps the first number of a series over all directions there
[numthreads(8, 8, 8)] void air(uint3 id : SV_DispatchThreadID) {
  const float3 whole = asfloat(field.Load3(0)), part = around((float2(id.xy) + 0.5) / float2(32.0, 16.0));
  float3 c = lerp(all(whole < 65504.0) ? whole : 0.0, part, (float(id.z) + 0.5) / 64.0) * P.amount + P.least, side = 0.0;
  if (P.outside > 0.0) {  // (2026-12-28) and the sky, as in `places`; the side it comes from, in the title's order: y, z, x, by what it is at most
    const float4 s = asfloat(field.Load4(32));
    const float w = 6.0 * P.outside * s.w / (s.w + lum(c) + 1e-9), part_of = w / (1.2 + w);
    c = lerp(c, s.rgb, part_of);
    side = float3(lum(asfloat(field.Load3(64))), lum(asfloat(field.Load3(80))), lum(asfloat(field.Load3(48)))) * (part_of * 0.6429 / max(lum(c), 1e-9));  // (0.2821 / 0.2533 / 1.732)
  }
  haze[id] = float4(c * 3.545, 1.0);
  haze_way[id] = float4(0.5 + 0.5 * clamp(side, -1.0, 1.0), 0.0);
}
// the one record of the cache: nine numbers a colour as halves, the first is the mean over all directions (an eighth of it); nothing stands in its way
[numthreads(8, 8, 1)] void record(uint2 id : SV_DispatchThreadID) {
  free_way[id] = 65504.0;
  if (any(id)) return;
  const uint2 n = fine();
  float4 sum = 0.0;
  for (uint y = 2; y < n.y; y += 4)
    for (uint x = 2; x < n.x; x += 4) {  // the light at what is near the camera counts most
      const float4 q = asfloat(field.Load4(kPlaces + (y * n.x + x) * 64));
      const float far = 1.0 + exp2(clamp(q.w, -10.0, 12.0));
      if (all(q.rgb >= 0.0) && all(q.rgb < 65504.0)) sum += float4(q.rgb, 1.0) / (far * far);
    }
  float3 near = sum.rgb / max(sum.w, 1e-9);
  if (P.outside > 0.0) {  // (2026-12-28) outside the white is the sky's colour, and a third at most that of what the camera happens to look at
    const float4 s = asfloat(field.Load4(32));
    if (s.w > 0.0) near = lerp(near, (s.rgb + near * min(0.5, 0.5 * s.w / max(lum(near), 1e-9))) / 1.5, P.outside);
  }
  const float3 c = clamp((near * P.amount + P.least) * asfloat(now.Load(P.now_at * 4)) * (3.545 / 8.0), 0.0, 60000.0);
  const uint at = P.was_at * 4;
  was.Store4(at, uint4(f32tof16(c.r) | f32tof16(c.g) << 16, f32tof16(c.b), 0, 0)), was.Store4(at + 16, uint4(0, 0, 0, 0)), was.Store4(at + 32, uint4(0, 0, 0, 0)), was.Store2(at + 48, uint2(0, 0));
}
)";

}  // namespace gdk::hle::d3d12x::rays_out
