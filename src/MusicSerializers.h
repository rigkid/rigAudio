#pragma once

/**
 * @file
 * @brief Register `rig.music.*` codecs on a document serializer registry.
 */

namespace rigkit {
namespace project {
class ComponentSerializerRegistry;
}

namespace music {

void registerProjectSerializers(project::ComponentSerializerRegistry& registry);

} // namespace music
} // namespace rigkit
