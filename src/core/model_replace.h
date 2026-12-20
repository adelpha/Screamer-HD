#pragma once
// (ours) 3D models in the texture folder that stand in for a track's objects: Wavefront .obj
// files named <anything>_<key>.obj, key the 12 hex digits of object_key, in a folder of the
// texture folder named "models" (or anywhere in it). They are drawn instead of the object
// wherever the track places it; the object's own data stays for everything else, so only
// objects that nothing drives into can be replaced (scenery: not the road and walls the cars
// meet, nothing animated).
//
// The .obj: positions in the game's units, y up, as objexport writes the original (x mirrored
// from the game's own axes, so that it is not mirrored in a modelling program), faces turning
// anticlockwise seen from the front. usemtl names a picture in the models folder, <name>.png
// (its _emit, _light, _fullbright, _bloom and _gloss maps beside it as <name>_emit.png and so
// on), or one of the track's own materials by its number, as objexport names them (213_...).
// Faces of more than 6 corners are cut into triangles. Faces with holes: a picture with
// transparent texels.

#include "core/track.h"

#include <cstdint>
#include <string>

namespace scr {

class TexturePack;

// What a track object is known by (48 bits): a hash of its parts, corners, texture coordinates
// and faces. The file names hold it, so it must never change.
uint64_t object_key(const Model& m);
// The key of a model's picture <name>.png (TexturePack::scan files it under it).
uint64_t model_texture_key(const std::string& name);

// The object as a Wavefront .obj (as the replacements are read). material_name: what usemtl says
// for a face's material.
std::string object_to_obj(const Model& m, const MaterialLibrary& lib, const Palette& palette, const std::string& title);
// The name objexport gives a material: its number, its texture's hash, size and type.
std::string material_obj_name(const MaterialLibrary& lib, const Material& m, const Palette& palette);

// Puts the pack's models in place of the track's objects; how many objects. Their pictures
// become new materials of the track (in its palette, for the software renderer; the pack's
// picture for the hardware renderer). Messages go to the log.
int replace_models(Track& t, const TexturePack& pack);

} // namespace scr
