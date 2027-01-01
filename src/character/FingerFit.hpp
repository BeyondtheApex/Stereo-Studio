#pragma once
#include "Character.hpp"
#include "ContactObject.hpp"

namespace studio {

// Built only for an explicitly requested surface reach. Copies share an
// immutable calibration. No history, runtime asset loads or script callbacks.
class FingerFit {
public:
    void bind(const Character&,bool left);
    size_t storageBytes()const noexcept;
    bool available()const noexcept;

    // Read the settled wrist. Adjust only unowned finger entries in request.
    // The caller resamples the entire pose once, then verifies the final
    // clearance against HandProbe; request and time must correspond to actor.
    // explicitGrip is true even on zero-valued authored whole-hand tracks.
    // excessGap is max(surface.desired - authoredGap, 0) in world metres.
    // This releases the fingers when the palm withdraws. It excludes any
    // gap deliberately specified by the artist. Zero preserves full contact.
    bool apply(const Character& actor,const Animation&,CharacterPose& request,
               const ContactObject&,float weight,bool explicitGrip,float excessGap=0)const;
private:
    struct Data;
    std::shared_ptr<const Data> data_;
};

} // namespace studio
