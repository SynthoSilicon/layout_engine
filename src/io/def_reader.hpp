#pragma once
#include <optional>
#include <string>
#include <vector>
#include <memory>
#include "../lefdef/def/include/defrReader.hpp"
#include "../database/database.hpp"
#include "../database/wire_helpers.hpp"
#include "spdlog/spdlog.h"
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace le
{
    /// @brief One DEF COMPONENTS entry, as read_component_placements gives it.
    struct DefComponentPlacement
    {
        std::string name; ///< the instance
        std::string cell; ///< the macro it places
        PlacementStatus status = PlacementStatus::UNPLACED;
        /// In the requested database units; unset with no placement.
        std::optional<Point> location;
        std::optional<Orientation> orientation;
    };

    /// @brief What read_component_placements read from a DEF.
    struct DefComponentPlacements
    {
        std::string design; ///< the DESIGN name, empty if the file has none
        std::vector<DefComponentPlacement> components;
        /// Components with an unrecognized orientation; not in `components`.
        std::vector<std::string> invalid;
    };

    // DEFReader: DESIGN/VERSION/UNITS/DIEAREA/ROW/TRACKS/GCELLGRID/
    // COMPONENTS/PINS/BLOCKAGES/VIAS/REGIONS/NETS/SPECIALNETS/
    // NONDEFAULTRULES. Mirrors
    // LEFReader's own shape (callback-registration-then-defrRead driver,
    // instance-held parser-scratch state, thread_local message-bridging for
    // the no-userData log callbacks) as closely as the two vendored parsers'
    // own APIs allow - see that class's own comments for the reasoning
    // behind each convention repeated here.
    class DEFReader
    {
    public:
        int read_def(std::string filename, Root &root, std::string library_name);
        /// @brief Reads only a DEF's DESIGN, UNITS and COMPONENTS into
        /// `placements`, locations rescaled onto `database_units` (as given
        /// when 0), touching no database. 0 on success, as read_def; 3 for
        /// a file with no COMPONENTS section.
        int read_component_placements(const std::string &filename, double database_units, DefComponentPlacements &placements);

        // See LEFReader::messages() - same contract, cleared and
        // repopulated at the start of every read_def() call.
        const std::vector<std::string> &messages() const { return messages_; }

    private:
        // read_def without the rollback: may return an error with objects created.
        int read_def_contents(std::string filename, Root &root, std::string library_name);
        static int defrDesignCbkFn(defrCallbackType_e typ, const char *name, void *user_data);
        static int defrVersionCbkFn(defrCallbackType_e typ, double version, void *user_data);
        static int defrUnitsCbkFn(defrCallbackType_e typ, double units, void *user_data);
        static int defrDieAreaCbkFn(defrCallbackType_e typ, defiBox *box, void *user_data);
        static int defrRowCbkFn(defrCallbackType_e typ, defiRow *row, void *user_data);
        static int defrTrackCbkFn(defrCallbackType_e typ, defiTrack *track, void *user_data);
        static int defrGcellGridCbkFn(defrCallbackType_e typ, defiGcellGrid *grid, void *user_data);
        static int defrComponentCbkFn(defrCallbackType_e typ, defiComponent *component, void *user_data);
        static int defrPinCbkFn(defrCallbackType_e typ, defiPin *pin, void *user_data);
        static int defrBlockageCbkFn(defrCallbackType_e typ, defiBlockage *blockage, void *user_data);
        static int defrViaCbkFn(defrCallbackType_e typ, defiVia *via, void *user_data);
        static int defrRegionCbkFn(defrCallbackType_e typ, defiRegion *region, void *user_data);
        static int defrNetCbkFn(defrCallbackType_e typ, defiNet *net, void *user_data);
        static int defrSNetCbkFn(defrCallbackType_e typ, defiNet *net, void *user_data);
        static int defrNonDefaultCbkFn(defrCallbackType_e typ, defiNonDefault *rule, void *user_data);
        // Shared by both - a NET and a SPECIALNET arrive as the same
        // defiNet type (defrNetCbkFnType), only distinguished by which
        // callback fired.
        static int read_net(defiNet *net, void *user_data, bool is_special);
        // read_component_placements' callbacks.
        static int defrPlacementDesignCbkFn(defrCallbackType_e typ, const char *name, void *user_data);
        static int defrPlacementUnitsCbkFn(defrCallbackType_e typ, double units, void *user_data);
        static int defrPlacementComponentCbkFn(defrCallbackType_e typ, defiComponent *component, void *user_data);
        static int defrPlacementComponentEndCbkFn(defrCallbackType_e typ, void *data, void *user_data);

        // Registered for both defrSetLogFunction and
        // defrSetWarningLogFunction - see LEFReader::lefrLogFn's own
        // comment (this vendored parser's DEFI_LOG_FUNCTION/
        // DEFI_WARNING_LOG_FUNCTION carry no userData either).
        static void defrLogFn(const char *msg);

        // Builds a Polygon from a DIEAREA defiBox - its own >2-point form
        // (5.6+, defiBox::getPoint()) if present, else the plain 2-corner
        // xl/yl/xh/yh rect shorthand (via Geometry::rect_to_polygon, same
        // helper LEFReader's own post_process() fallback uses). unit_scale
        // (see unit_scale_'s own comment) is applied to every point.
        static Polygon polygon_from_die_area(defiBox *box, double unit_scale);

        Root *root_;
        std::string library_name_;
        LibraryId library_id_;
        DesignId design_id_;
        LayoutId layout_id_;
        // Only needed for NONDEFAULTRULES (NonDefaultRule.technology) -
        // reused/created the same "is_technology_empty() ? create :
        // reuse first" way LEFReader::read_lef does, since a DEF file is
        // routinely read after a LEF file already populated the shared
        // Technology.
        TechnologyId technology_id_;
        // Almost every DEF coordinate/dimension value is a raw database-unit
        // integer already expressed at *this file's own* UNITS DISTANCE
        // MICRONS scale (see defrUnitsCbkFn's own comment) - not
        // necessarily the shared Technology's scale, if this DEF disagrees
        // with an already-established Technology (e.g. from an earlier LEF
        // read). Set once by defrUnitsCbkFn (which always fires before any
        // geometry callback - DEF's own grammar puts UNITS ahead of DIEAREA/
        // ROW/TRACKS/... unconditionally) to
        // technology->database_units_microns / (this DEF's own units), so
        // every later raw value gets rescaled onto the Technology's actual
        // shared grid instead of being stored as if it were already there.
        // 1.0 (i.e. a no-op) whenever this DEF's own units already match -
        // the overwhelmingly common case.
        double unit_scale_ = 1.0;
        // Routed vias by name, resolved once per read (VIAS precedes NETS).
        std::unordered_map<std::string, WireViaTarget> wire_vias_;
        // The nets read from NETS [0] and SPECIALNETS [1]: a net may be in
        // both sections, but only once in each.
        std::unordered_set<std::string> nets_read_[2];
        // A rule in this DEF had a width that can't be one, which fails the read.
        bool invalid_rule_ = false;
        // Rules NETS names that nothing defines, which fail the read once
        // every one is known.
        struct UnknownRule
        {
            std::string first_net;
            size_t nets = 0;
        };
        std::map<std::string, UnknownRule> unknown_rules_;
        std::vector<std::string> messages_;
        // read_component_placements' state: the units to rescale onto,
        // what it has read, and whether COMPONENTS ended (it then stops
        // the parse, which defrRead reports as nonzero).
        double target_units_ = 0;
        DefComponentPlacements component_placements_;
        std::unordered_set<std::string> components_seen_;
        bool components_done_ = false;
    };
}
