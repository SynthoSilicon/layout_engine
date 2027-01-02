"""
Root: root.hpp declares it, with only trivial members and templates
defined inline; root.cpp (SOURCE_COMMON_TEMPLATE) defines the members that
touch every class, and root_<n>.cpp (SOURCE_CLASSES_TEMPLATE) each class's
create/update/delete/retire/restore/index members, a fixed number of files
with the classes spread across them (generator.ROOT_SOURCE_COUNT). Every
translation unit includes root.hpp, so a body inline there is compiled
once per translation unit.

MACROS is shared by all three: `define` emits one out-of-line member as a
declaration (`d` false, in root.hpp) or as its `Root::` definition (`d`
true, with its body from the call block).
"""

MACROS = """
{%- macro define(d, ret, name, params, def_params=none, static=false, const=false) -%}
{%- if d %}
    {{ret}} Root::{{name}}({{def_params if def_params is not none else params}}){{" const" if const}} {
{{- caller() }}
    }
{%- else %}
        {{"static " if static}}{{ret}} {{name}}({{params}}){{" const" if const}};
{%- endif %}
{%- endmacro %}

{%- macro class_ops(klass, d) %}
        {%- set snake = klass.to_snake_case() %}
        {%- set list_parents = klass.list_parent_fields() %}
        {%- if not d %}
        /// @brief Create a {{klass.name}} object
        {%- for field in klass.get_ordered_fields() %}
            {%- if field.unique_per_parent %}
        ///
        /// Fallible: returns an invalid {{klass.name}}Id (rather than
        /// inserting) if a sibling {{klass.name}} sharing the same
        /// {{klass.get_parent_field().name}} already has this {{field.name}}
        /// (unique_per_parent) - matches this codebase's existing
        /// Id::valid() sentinel convention for "no" rather than adding a
        /// new failure signal.
            {%- endif %}
        {%- endfor %}
        {%- for field in klass.get_singular_parent_fields() %}
        ///
        /// Fallible: returns an invalid {{klass.name}}Id if the
        /// {{field.name}}'s {{field.parent}} is already set (one per
        /// {{field.type}}).
        {%- endfor %}
        {%- for field in klass.get_global_unique_fields() %}
        ///
        /// Fallible: returns an invalid {{klass.name}}Id if another
        /// {{klass.name}} already has this {{field.name}} (unique across the Root).
        {%- endfor %}
        {%- endif %}
        {%- call define(d, klass.name ~ "Id", "create_" ~ snake, klass.name ~ "Data data") %}
        {%- for field in klass.get_ordered_fields() %}
            {%- if field.unique_per_parent %}
            if (data.{{klass.get_parent_field().name}}.valid()) {
                auto& siblings_{{field.name}} = index_.{{snake}}_by_{{field.name}}[data.{{klass.get_parent_field().name}}];
                if (siblings_{{field.name}}.find(data.{{field.name}}) != siblings_{{field.name}}.end())
                    return {{klass.name}}Id{};
            }
            {%- endif %}
        {%- endfor %}
        {%- for field in klass.get_singular_parent_fields() %}
            if (data.{{field.accessor}}.valid() && index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.contains(data.{{field.accessor}}))
                return {{klass.name}}Id{};
        {%- endfor %}
        {%- for field in klass.get_global_unique_fields() %}
            if (index_.{{snake}}_by_{{field.name}}.contains(data.{{field.name}}))
                return {{klass.name}}Id{};
        {%- endfor %}
            {{klass.name}}Id id = {{snake}}_.create(std::move(data));
            log_change_(ChangeKlass::{{klass.name}}, ChangeOp::CREATE, id, change_parent_(id, *{{snake}}_.get(id)));
            if (creation_journal_)
                creation_journal_->push_back(CreatedObject{ChangeKlass::{{klass.name}}, id.index, id.generation});
            index_insert_{{snake}}_(id, *{{snake}}_.get(id));
            return id;
        {%- endcall %}
        {%- if not d %}

        /// @brief Update an existing {{klass.name}} in place - the only way
        /// its fields change after creation{% if klass.get_owner_fields() %} (its owner moves with
        /// set_{{snake}}_owner()){% endif %}. Every parameter beyond `id`{% if klass.get_parent_fields() | length == 1 %}
        /// but the parent (an invalid id leaves it unchanged){% endif %} is a std::optional<T>:
        /// present means apply, nullopt leaves the field unchanged.
        /// Atomic: every check runs before anything changes, so false
        /// means nothing was applied - `id` doesn't exist{% if klass.get_unique_per_parent_fields() %}, or another
        /// {{klass.name}} under the resulting {{klass.get_parent_field().name}} already has the resulting
        /// {{klass.get_unique_per_parent_fields()[0].name}}{% endif %}{% if klass.get_parent_fields() | length == 1 and klass.get_singular_parent_fields() %}, or the new {{klass.get_parent_fields()[0].name}} already has a {{klass.get_parent_fields()[0].parent}}{% endif %}{% for field in klass.get_global_unique_fields() %}, or another {{klass.name}} already has the requested {{field.name}}{% endfor %}.
        {%- endif %}
        {%- call define(d, "bool", "update_" ~ snake, klass.update_root_params(), klass.update_root_params(defaults=False)) %}
            const auto *before = {{snake}}_.get(id);
            if (!before) return false;
            const ChangeParent parent_before = change_parent_(id, *before);
            const bool applied = [&]() -> bool {
{{emit.root.update_root_body(klass)}}
            }();
            if (applied) {
                log_change_(ChangeKlass::{{klass.name}}, ChangeOp::UPDATE, id, parent_before);
                const ChangeParent parent_after = change_parent_(id, *{{snake}}_.get(id));
                if (!(parent_after == parent_before))
                    log_change_(ChangeKlass::{{klass.name}}, ChangeOp::UPDATE, id, parent_after);
            }
            return applied;
        {%- endcall %}
        {%- if not d %}

        /// @brief Record an in-place edit of a {{klass.name}} made through
        /// the mutable get_{{snake}}() pointer, which the
        /// change log can't see on its own. Call once per edited object.
        {%- endif %}
        {%- call define(d, "void", "note_" ~ snake ~ "_changed", klass.name ~ "Id id") %}
            if (const auto *d = {{snake}}_.get(id))
                log_change_(ChangeKlass::{{klass.name}}, ChangeOp::NOTE, id, change_parent_(id, *d));
        {%- endcall %}
        {%- if not d %}

        /// @brief Erase the {{klass.name}} at {{klass.name}}Id, cleaning up
        /// any parent/index bookkeeping that referenced it. Does not
        /// cascade to children referencing this id - a child holding a
        /// now-dangling {{klass.name}}Id degrades gracefully the same way
        /// any other not-found lookup already does (see get_{{snake}}()),
        /// rather than being eagerly deleted itself. False (no-op) if id
        /// doesn't exist.
        {%- endif %}
        {%- call define(d, "bool", "delete_" ~ snake, klass.name ~ "Id id") %}
            const auto* existing = {{snake}}_.get(id);
            if (!existing) return false;
            log_change_(ChangeKlass::{{klass.name}}, ChangeOp::DELETE, id, change_parent_(id, *existing));
            unindex_{{snake}}_(id, *existing, nullptr);
            return {{snake}}_.erase(id);
        {%- endcall %}
        {%- if not d %}

        /// @brief delete_{{snake}}() for an undoable edit:
        /// the object is gone, but its id stays reserved until release()
        /// so restore() can bring it back at the same id - nothing else can
        /// take the slot meanwhile. Returns what restore() needs, or
        /// nullopt if `id` doesn't exist.
        {%- endif %}
        {%- call define(d, "std::optional<" ~ klass.name ~ "Retired>", "retire", klass.name ~ "Id id") %}
            const auto* existing = {{snake}}_.get(id);
            if (!existing) return std::nullopt;
            log_change_(ChangeKlass::{{klass.name}}, ChangeOp::DELETE, id, change_parent_(id, *existing));
            {{klass.name}}Retired retired;
            retired.positions.fill({{klass.name}}Retired::kNotListed);
            unindex_{{snake}}_(id, *existing, &retired.positions);
            retired.data = std::move(*{{snake}}_.retire(id));
            return retired;
        {%- endcall %}
        {%- if not d %}

        /// @brief Bring back a retire()d {{klass.name}} at its own id and
        /// child-list positions, moving its data out of `retired`. False
        /// (nothing changed, `retired` intact) if `id` isn't retired or
        /// create_{{snake}}()'s uniqueness checks fail.
        {%- endif %}
        {%- call define(d, "bool", "restore", klass.name ~ "Id id, " ~ klass.name ~ "Retired& retired") %}
            if (!restorable_{{snake}}_(id, retired.data)) return false;
            {{snake}}_.restore(id, std::move(retired.data));
            const auto& restored = *{{snake}}_.get(id);
            log_change_(ChangeKlass::{{klass.name}}, ChangeOp::CREATE, id, change_parent_(id, restored));
            index_insert_{{snake}}_(id, restored, &retired.positions);
            return true;
        {%- endcall %}
        {%- if not d %}

        /// @brief Give a retire()d id's slot back for reuse - when no undo
        /// step can restore it any more. A no-op if `id` isn't retired.
        void release({{klass.name}}Id id) { {{snake}}_.release(id); }

        /// @brief retire() for many {{klass.name}}s at once, in time linear
        /// in the ids plus the child lists they leave: each list is
        /// compacted in one pass. Skips ids that don't exist or repeat.
        /// Returns what restore_batch() needs, in `ids`' order.
        {%- endif %}
        {%- call define(d, "std::vector<std::pair<" ~ klass.name ~ "Id, " ~ klass.name ~ "Retired>>", "retire_batch", "std::span<const " ~ klass.name ~ "Id> ids") %}
            std::vector<std::pair<{{klass.name}}Id, {{klass.name}}Retired>> retired;
            retired.reserve(ids.size());
            std::unordered_map<{{klass.name}}Id, size_t> entry; // id -> its place in `retired`
            entry.reserve(ids.size());
        {%- for field in list_parents %}
            std::vector<{{field.type}}Id> parents{{loop.index0}};
        {%- endfor %}
            for (const {{klass.name}}Id id : ids) {
                const auto* existing = {{snake}}_.get(id);
                if (!existing || !entry.emplace(id, retired.size()).second) continue;
                log_change_(ChangeKlass::{{klass.name}}, ChangeOp::DELETE, id, change_parent_(id, *existing));
        {%- for field in list_parents %}
                if (existing->{{field.accessor}}.valid())
                    parents{{loop.index0}}.push_back(existing->{{field.accessor}});
        {%- endfor %}
                retired.emplace_back(id, {{klass.name}}Retired{}).second.positions.fill({{klass.name}}Retired::kNotListed);
                unindex_{{snake}}_(id, *existing, nullptr, /*lists=*/false);
            }
        {%- for field in list_parents %}
            unlist_batch_(index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}, parents{{loop.index0}}, entry, retired, {{loop.index0}});
        {%- endfor %}
            for (auto& [id, r] : retired)
                r.data = std::move(*{{snake}}_.retire(id));
            return retired;
        {%- endcall %}
        {%- if not d %}

        /// @brief restore() for a retire_batch() result, each child list
        /// rebuilt in one pass. All or nothing: false (nothing changed) if
        /// any id isn't retired or restore()'s uniqueness checks fail.
        {%- endif %}
        {%- call define(d, "bool", "restore_batch", "std::vector<std::pair<" ~ klass.name ~ "Id, " ~ klass.name ~ "Retired>>& retired") %}
            for (const auto& [id, r] : retired)
                if (!restorable_{{snake}}_(id, r.data)) return false;
        {%- for field in list_parents %}
            std::vector<std::tuple<{{field.type}}Id, uint32_t, {{klass.name}}Id>> inserts{{loop.index0}};
        {%- endfor %}
            for (auto& [id, r] : retired) {
                {{snake}}_.restore(id, std::move(r.data));
                const auto& restored = *{{snake}}_.get(id);
                log_change_(ChangeKlass::{{klass.name}}, ChangeOp::CREATE, id, change_parent_(id, restored));
                index_insert_{{snake}}_(id, restored, nullptr, /*lists=*/false);
        {%- for field in list_parents %}
                if (restored.{{field.accessor}}.valid())
                    inserts{{loop.index0}}.emplace_back(restored.{{field.accessor}}, r.positions[{{loop.index0}}], id);
        {%- endfor %}
            }
        {%- for field in list_parents %}
            relist_batch_(index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}, inserts{{loop.index0}});
        {%- endfor %}
            return true;
        {%- endcall %}
        {%- if not d %}

        /// @brief delete_{{snake}}() for many ids, linear
        /// like retire_batch(). Returns how many were deleted.
        {%- endif %}
        {%- call define(d, "size_t", "erase_batch", "std::span<const " ~ klass.name ~ "Id> ids") %}
            const auto retired = retire_batch(ids);
            for (const auto& entry : retired)
                {{snake}}_.release(entry.first);
            return retired.size();
        {%- endcall %}
        {%- if not d %}

        /// @brief delete_{{snake}}(), overloaded on the id type for generic callers.
        bool erase({{klass.name}}Id id) { return delete_{{snake}}(id); }
        {%- endif %}
        {%- if klass.get_owner_fields() %}
        {%- if not d %}

        /// @brief Set {{klass.name}}'s owner (which owner field, and that
        /// parent), moving it from the old owner's child list to the new
        /// one's. False (no-op) if id doesn't exist{% if klass.get_singular_parent_fields() | selectattr("owner") | list %}, or if the new owner's
        /// single slot for it ({%- for field in klass.get_singular_parent_fields() | selectattr("owner") -%}{{field._parent_klass.name}}.{{field.parent}}{% if not loop.last %}, {% endif %}{%- endfor -%}) is already taken{% endif %}.
        {%- endif %}
        {%- call define(d, "bool", "set_" ~ snake ~ "_owner", klass.name ~ "Id id, " ~ klass.owner_type_name() ~ " value") %}
            auto* existing = {{snake}}_.get(id);
            if (!existing) return false;
            if (existing->owner == value) return true;
            {%- for field in klass.get_singular_parent_fields() | selectattr("owner") %}
            if (value.kind == {{klass.name}}OwnerKind::{{field.owner_kind()}} && index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.contains({{field.type}}Id{value.index, value.generation}))
                return false;
            {%- endfor %}
            const ChangeParent parent_before = change_parent_(id, *existing);
            log_change_(ChangeKlass::{{klass.name}}, ChangeOp::UPDATE, id, parent_before);
            switch (existing->owner.kind)
            {
            {%- for field in klass.get_owner_fields() %}
            case {{klass.name}}OwnerKind::{{field.owner_kind()}}:
                {%- if field._parent_field.is_list %}
            {
                auto& old_siblings = index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}[existing->{{field.accessor}}];
                old_siblings.erase(std::remove(old_siblings.begin(), old_siblings.end(), id), old_siblings.end());
                break;
            }
                {%- else %}
            {
                auto it = index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.find(existing->{{field.accessor}});
                if (it != index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.end() && it->second == id)
                    index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.erase(it);
                break;
            }
                {%- endif %}
            {%- endfor %}
            case {{klass.name}}OwnerKind::None:
                break;
            }
            existing->owner = value;
            index_insert_{{snake}}_owner_(id, *existing, nullptr, /*lists=*/true);
            const ChangeParent parent_after = change_parent_(id, *existing);
            if (!(parent_after == parent_before))
                log_change_(ChangeKlass::{{klass.name}}, ChangeOp::UPDATE, id, parent_after);
            return true;
        {%- endcall %}
        {%- endif %}
        {%- if not d %}

        /// @brief rebuild_indexes() for {{klass.name}} alone, into an index
        /// that has no {{klass.name}} entries yet. Each class fills only its
        /// own index maps (its by-field lookups, the child lists its parent
        /// fields name, and the inverse lists its references name), so
        /// different classes' calls may run
        /// concurrently - the native file loader does. Appends to
        /// `problems`; doesn't touch the change log.
        {%- endif %}
        {%- call define(d, "void", "rebuild_" ~ snake ~ "_index", "std::vector<std::string>& problems") %}
            {{snake}}_.for_each_id([&]({{klass.name}}Id id) {
                [[maybe_unused]] const auto& d = *{{snake}}_.get(id);
            {%- for field in klass.get_ordered_fields() %}
                {%- if field.unique_per_parent %}
                if (d.{{klass.get_parent_field().name}}.valid()) {
                    const auto& siblings = index_.{{snake}}_by_{{field.name}}[d.{{klass.get_parent_field().name}}];
                    if (siblings.find(d.{{field.name}}) != siblings.end())
                        problems.push_back("{{klass.name}} " + std::to_string(id.index) + ": duplicate {{field.name}} under the same {{klass.get_parent_field().name}}");
                }
                {%- elif field.index %}
                if (index_.{{snake}}_by_{{field.name}}.contains(d.{{field.name}}))
                    problems.push_back("{{klass.name}} " + std::to_string(id.index) + ": duplicate {{field.name}}");
                {%- endif %}
            {%- endfor %}
                index_insert_{{snake}}_(id, d);
            });
        {%- endcall %}
{%- endmacro %}

{%- macro class_private_ops(klass, d) %}
        {%- set snake = klass.to_snake_case() %}
        {%- set list_parents = klass.list_parent_fields() %}
        {%- set positions_type = "std::array<uint32_t, " ~ (list_parents | length) ~ ">" %}
        {%- if not d %}
        // Whether a retired `id` can come back holding `data`: create's
        // uniqueness checks.
        {%- endif %}
        {%- call define(d, "bool", "restorable_" ~ snake ~ "_", klass.name ~ "Id id, [[maybe_unused]] const " ~ klass.name ~ "Data& data", const=true) %}
            if (!{{snake}}_.is_retired(id)) return false;
        {%- for field in klass.get_ordered_fields() %}
            {%- if field.unique_per_parent %}
            if (data.{{klass.get_parent_field().name}}.valid()) {
                auto it = index_.{{snake}}_by_{{field.name}}.find(data.{{klass.get_parent_field().name}});
                if (it != index_.{{snake}}_by_{{field.name}}.end() && it->second.contains(data.{{field.name}}))
                    return false;
            }
            {%- endif %}
        {%- endfor %}
        {%- for field in klass.get_singular_parent_fields() %}
            if (data.{{field.accessor}}.valid() && index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.contains(data.{{field.accessor}}))
                return false;
        {%- endfor %}
        {%- for field in klass.get_global_unique_fields() %}
            if (index_.{{snake}}_by_{{field.name}}.contains(data.{{field.name}}))
                return false;
        {%- endfor %}
            return true;
        {%- endcall %}
        {%- if not d %}

        // Drops `id` from every index; with `positions`, records where it
        // was in each parent's child list. Without `lists` the parents'
        // child lists are left to the caller.
        {%- endif %}
        {%- set unindex_params = "[[maybe_unused]] " ~ klass.name ~ "Id id, [[maybe_unused]] const " ~ klass.name ~ "Data& d, [[maybe_unused]] " ~ positions_type ~ "* positions, [[maybe_unused]] bool lists" %}
        {%- call define(d, "void", "unindex_" ~ snake ~ "_", unindex_params ~ " = true", unindex_params) %}
        {%- for field in klass.get_ordered_fields() %}
            {%- if field.parent %}
                {%- if field._parent_field.is_list %}
            if (lists) {
                auto it = index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.find(d.{{field.accessor}});
                if (it != index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.end()) {
                    // A cascade or a rolled-back read removes the newest child,
                    // a loop over the list the oldest: both are found at once.
                    const auto found = find_child_(it->second, id);
                    if (found != it->second.end()) {
                        if (positions)
                            (*positions)[{{list_parents.index(field)}}] = static_cast<uint32_t>(found - it->second.begin());
                        it->second.erase(found);
                    }
                }
            }
                {%- else %}
            {
                auto it = index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.find(d.{{field.accessor}});
                if (it != index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.end() && it->second == id)
                    index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}.erase(it);
            }
                {%- endif %}
            {%- elif field.index and field.unique_per_parent %}
            {
                auto it = index_.{{snake}}_by_{{field.name}}.find(d.{{klass.get_parent_field().name}});
                if (it != index_.{{snake}}_by_{{field.name}}.end())
                    it->second.erase(d.{{field.name}});
            }
            {%- elif field.index %}
            index_.{{snake}}_by_{{field.name}}.erase(d.{{field.name}});
            {%- endif %}
        {%- endfor %}
        {%- for field in klass.get_ordered_fields() if field.inverse %}
            inverse_remove_{{snake}}_{{field.name}}_(id, d.{{field.name}});
        {%- endfor %}
        {%- for field in klass.get_ordered_fields() %}
            {%- if field.is_child and field.is_list %}
            // A deleted parent's own list keys go once its children have.
            if (auto own = index_.{{snake}}_{{field.name}}.find(id); own != index_.{{snake}}_{{field.name}}.end() && own->second.empty())
                index_.{{snake}}_{{field.name}}.erase(own);
                {%- set child = field._child_klass %}
                {%- if child and not field.is_inverse() and child.get_unique_per_parent_fields() and child.get_parent_fields() | length == 1 and child.get_parent_field().type == klass.name %}
            if (auto bucket = index_.{{child.to_snake_case()}}_by_{{child.get_unique_per_parent_fields()[0].name}}.find(id); bucket != index_.{{child.to_snake_case()}}_by_{{child.get_unique_per_parent_fields()[0].name}}.end() && bucket->second.empty())
                index_.{{child.to_snake_case()}}_by_{{child.get_unique_per_parent_fields()[0].name}}.erase(bucket);
                {%- endif %}
            {%- endif %}
        {%- endfor %}
        {%- endcall %}
        {%- if klass.get_owner_fields() %}
        {%- call define(d, "void", "index_insert_" ~ snake ~ "_owner_", klass.name ~ "Id id, const " ~ klass.name ~ "Data& d, [[maybe_unused]] const " ~ positions_type ~ "* positions, [[maybe_unused]] bool lists") %}
            switch (d.owner.kind)
            {
            {%- for field in klass.get_owner_fields() %}
            case {{klass.name}}OwnerKind::{{field.owner_kind()}}:
                {%- if field._parent_field.is_list %}
                if (lists)
                    insert_child_(index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}[d.{{field.accessor}}], id, positions ? (*positions)[{{list_parents.index(field)}}] : UINT32_MAX);
                {%- else %}
                index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}[d.{{field.accessor}}] = id;
                {%- endif %}
                break;
            {%- endfor %}
            case {{klass.name}}OwnerKind::None:
                break;
            }
        {%- endcall %}
        {%- endif %}
        {%- if not d %}
        // With `positions` (from retire()), puts `id` back where it was in
        // each parent's child list; otherwise appends it. Without `lists`
        // the parents' child lists are left to the caller.
        {%- endif %}
        {%- set insert_params = "[[maybe_unused]] " ~ klass.name ~ "Id id, [[maybe_unused]] const " ~ klass.name ~ "Data& d, [[maybe_unused]] const " ~ positions_type ~ "* positions" %}
        {%- call define(d, "void", "index_insert_" ~ snake ~ "_", insert_params ~ " = nullptr, [[maybe_unused]] bool lists = true", insert_params ~ ", [[maybe_unused]] bool lists") %}
        {%- if klass.get_owner_fields() %}
            index_insert_{{snake}}_owner_(id, d, positions, lists);
        {%- endif %}
        {%- for field in klass.get_ordered_fields() %}
            {%- if field.parent and not field.owner %}
                {%- if field._parent_field.is_list %}
            if (lists && d.{{field.accessor}}.valid())
                insert_child_(index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}[d.{{field.accessor}}], id, positions ? (*positions)[{{list_parents.index(field)}}] : UINT32_MAX);
                {%- else %}
            if (d.{{field.accessor}}.valid())
                index_.{{field._parent_klass.to_snake_case()}}_{{field.parent}}[d.{{field.accessor}}] = id;
                {%- endif %}
            {%- elif field.index and field.unique_per_parent %}
            if (d.{{klass.get_parent_field().name}}.valid())
                index_.{{snake}}_by_{{field.name}}[d.{{klass.get_parent_field().name}}][d.{{field.name}}] = id;
            {%- elif field.index %}
            index_.{{snake}}_by_{{field.name}}[d.{{field.name}}] = id;
            {%- endif %}
        {%- endfor %}
        {%- for field in klass.get_ordered_fields() if field.inverse %}
            inverse_insert_{{snake}}_{{field.name}}_(id, d.{{field.name}});
        {%- endfor %}
        {%- endcall %}
        {%- for field in klass.get_ordered_fields() if field.inverse %}
        {%- set list = "index_." ~ field._type_klass.to_snake_case() ~ "_" ~ field.inverse %}
        {%- set slots = "index_." ~ snake ~ "_" ~ field.name ~ "_slot" %}
        {%- if not d %}
        // Adds `id` to `target`'s {{field.inverse}} list (unordered).
        {%- endif %}
        {%- call define(d, "void", "inverse_insert_" ~ snake ~ "_" ~ field.name ~ "_", klass.name ~ "Id id, " ~ field.type ~ "Id target") %}
            if (!target.valid())
                return;
            auto& list = {{list}}[target];
            if ({{slots}}.size() <= id.index)
                {{slots}}.resize(static_cast<size_t>(id.index) + 1, UINT32_MAX);
            {{slots}}[id.index] = static_cast<uint32_t>(list.size());
            list.push_back(id);
        {%- endcall %}
        {%- if not d %}
        // Takes `id` out of `target`'s {{field.inverse}} list by moving the
        // last entry into its place.
        {%- endif %}
        {%- call define(d, "void", "inverse_remove_" ~ snake ~ "_" ~ field.name ~ "_", klass.name ~ "Id id, " ~ field.type ~ "Id target") %}
            if (!target.valid())
                return;
            const auto it = {{list}}.find(target);
            if (it == {{list}}.end())
                return;
            auto& list = it->second;
            uint32_t at = id.index < {{slots}}.size() ? {{slots}}[id.index] : UINT32_MAX;
            if (at >= list.size() || list[at] != id)
            {
                const auto found = std::find(list.begin(), list.end(), id);
                if (found == list.end())
                    return;
                at = static_cast<uint32_t>(found - list.begin());
            }
            list[at] = list.back();
            {{slots}}[list[at].index] = at;
            list.pop_back();
            if (list.empty())
                {{list}}.erase(it);
        {%- endcall %}
        {%- endfor %}
{%- endmacro %}

{%- macro common_ops(schema, d) %}
        {%- if not d %}
        /// @brief delete_<klass>() of the object `created` names. False if it's gone.
        {%- endif %}
        {%- call define(d, "bool", "delete_created", "const CreatedObject &created") %}
            switch (created.klass) {
            {%- for klass in schema.get_pool_classes() %}
            case ChangeKlass::{{klass.name}}:
                return delete_{{klass.to_snake_case()}}({{klass.name}}Id{created.index, created.generation});
            {%- endfor %}
            case ChangeKlass::None:
                break;
            }
            return false;
        {%- endcall %}
        {%- if not d %}

        /// @brief retire_batch() every object a creation journal names that
        /// still exists, class by class - for undoing a bulk operation.
        {%- endif %}
        {%- call define(d, "RetiredCreated", "retire_created", "std::span<const CreatedObject> created") %}
        {%- for klass in schema.get_pool_classes() %}
            std::vector<{{klass.name}}Id> {{klass.to_snake_case()}}_ids;
        {%- endfor %}
            for (const CreatedObject &object : created) {
                switch (object.klass) {
                {%- for klass in schema.get_pool_classes() %}
                case ChangeKlass::{{klass.name}}:
                    {{klass.to_snake_case()}}_ids.push_back({{klass.name}}Id{object.index, object.generation});
                    break;
                {%- endfor %}
                case ChangeKlass::None:
                    break;
                }
            }
            RetiredCreated retired;
        {%- for klass in schema.get_pool_classes() %}
            if (!{{klass.to_snake_case()}}_ids.empty())
                retired.{{klass.to_snake_case()}} = retire_batch(std::span<const {{klass.name}}Id>({{klass.to_snake_case()}}_ids));
        {%- endfor %}
            return retired;
        {%- endcall %}
        {%- if not d %}

        /// @brief restore_batch() everything retire_created() took out.
        /// False if any class couldn't be restored; the others still are.
        {%- endif %}
        {%- call define(d, "bool", "restore_created", "RetiredCreated &retired") %}
            bool restored = true;
        {%- for klass in schema.get_pool_classes() %}
            if (!retired.{{klass.to_snake_case()}}.empty()) {
                if (restore_batch(retired.{{klass.to_snake_case()}}))
                    retired.{{klass.to_snake_case()}}.clear();
                else
                    restored = false;
            }
        {%- endfor %}
            return restored;
        {%- endcall %}
        {%- if not d %}

        /// @brief release() every id retire_created() took out.
        {%- endif %}
        {%- call define(d, "void", "release_created", "const RetiredCreated &retired") %}
        {%- for klass in schema.get_pool_classes() %}
            for (const auto &entry : retired.{{klass.to_snake_case()}})
                release(entry.first);
        {%- endfor %}
        {%- endcall %}
        {%- if not d %}

        /// @brief The current owner of the (live) object `klass`/`index`/
        /// `generation` names - ChangeKlass::None if it's gone or has none.
        {%- endif %}
        {%- call define(d, "ChangeParent", "change_parent_of", "ChangeKlass klass, uint32_t index, uint32_t generation", const=true) %}
            switch (klass) {
        {%- for klass in schema.get_pool_classes() %}
            case ChangeKlass::{{klass.name}}:
                if (const auto *d = {{klass.to_snake_case()}}_.get({{klass.name}}Id{index, generation}))
                    return change_parent_({{klass.name}}Id{}, *d);
                return {};
        {%- endfor %}
            case ChangeKlass::None:
                return {};
            }
            return {};
        {%- endcall %}
        {%- if not d %}

        /// @brief The name of `klass`'s parent field number `slot`
        /// (ChangeParent::slot) - empty if out of range.
        {%- endif %}
        {%- call define(d, "std::string_view", "change_parent_field_name", "ChangeKlass klass, uint8_t slot", static=true) %}
            switch (klass) {
        {%- for klass in schema.get_pool_classes() %}
            case ChangeKlass::{{klass.name}}: {
                {%- if klass.get_parent_fields() %}
                static constexpr std::string_view names[] = {
                {%- for field in klass.get_parent_fields() %}"{{field.name}}"{% if not loop.last %}, {% endif %}{%- endfor -%}
                };
                return slot < std::size(names) ? names[slot] : std::string_view{};
                {%- else %}
                return {};
                {%- endif %}
            }
        {%- endfor %}
            case ChangeKlass::None:
                return {};
            }
            return {};
        {%- endcall %}
{%- endmacro %}

{%- macro whole_root_ops(schema, d) %}
        {%- if not d %}
        /// @brief Empty every pool and index, and saturate the change log
        /// (everything changed).
        {%- endif %}
        {%- call define(d, "void", "clear_all", "") %}
        {%- for klass in schema.get_pool_classes() %}
            {{klass.to_snake_case()}}_.clear();
        {%- endfor %}
            index_ = Index{};
            change_log_.saturate();
        {%- endcall %}
        {%- if not d %}

        /// @brief Take over every pool and index from `other` (which is
        /// left empty), saturating the change log - how the native file
        /// format's loader swaps in a fully built and validated Root only
        /// once nothing can fail any more. mutation_version() is kept
        /// (callers bump it), so a version-keyed cache can never mistake
        /// the new contents for an old version.
        {%- endif %}
        {%- call define(d, "void", "replace_contents_from", "Root&& other") %}
        {%- for klass in schema.get_pool_classes() %}
            {{klass.to_snake_case()}}_ = std::move(other.{{klass.to_snake_case()}}_);
        {%- endfor %}
            index_ = std::move(other.index_);
            other.clear_all();
            change_log_.saturate();
        {%- endcall %}
        {%- if not d %}

        /// @brief Rebuild every index from the pools, visiting each pool's
        /// live slots in index order - what create_<klass>() would have
        /// built had each object been created in that order. For after
        /// Pool::load_dense(). Returns a description of every
        /// unique_per_parent or global-index uniqueness violation found (the duplicate keeps the
        /// index entry of whichever came later, as create_ would never
        /// have allowed); empty means the data is consistent. Saturates
        /// the change log.
        {%- endif %}
        {%- call define(d, "std::vector<std::string>", "rebuild_indexes", "") %}
            std::vector<std::string> problems;
            index_ = Index{};
        {%- for klass in schema.get_pool_classes() %}
            rebuild_{{klass.to_snake_case()}}_index(problems);
        {%- endfor %}
            change_log_.saturate();
            return problems;
        {%- endcall %}
{%- endmacro %}
"""

TEMPLATE = (
    MACROS
    + """
#pragma once
#include "ids.hpp"
#include "pool.hpp"
#include "index.hpp"
{%- for klass in schema.classes %}
#include "{{klass.to_snake_case()}}.hpp"
{%- endfor %}
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {{schema.namespace}} {
    /// @brief A number no other Root in the process has or had. A Root that
    /// is copied or moved, to or from, takes a new one: its content is no
    /// longer what its number stood for.
    class RootSerial {
    public:
        RootSerial() = default;
        RootSerial(const RootSerial &) {}
        RootSerial(RootSerial &&other) noexcept { other.value_ = next(); }
        RootSerial &operator=(const RootSerial &) {
            value_ = next();
            return *this;
        }
        RootSerial &operator=(RootSerial &&other) noexcept {
            value_ = next();
            other.value_ = next();
            return *this;
        }
        uint64_t value() const { return value_; }

    private:
        static uint64_t next() {
            static std::atomic<uint64_t> last{0};
            return ++last;
        }
        uint64_t value_ = next();
    };

    /// @brief Which pool-backed class a ChangeLogEntry names.
    enum class ChangeKlass : uint16_t {
    {%- for klass in schema.get_pool_classes() %}
        {{klass.name}},
    {%- endfor %}
        None,
    };

    /// @brief What happened to the object a ChangeLogEntry names. NOTE
    /// marks an in-place edit made through a mutable get_<klass>()
    /// pointer, reported by its caller via note_<klass>_changed(). BULK
    /// names no object (index/generation 0, no parent): many objects of
    /// its class changed at once (a batch create), unlisted.
    enum class ChangeOp : uint8_t { CREATE, UPDATE, DELETE, NOTE, BULK };

    /// @brief An object's owner at the time a ChangeLogEntry was
    /// recorded: its first set parent field - `slot` is that field's index
    /// among the class's parent fields (Root::change_parent_field_name
    /// names it) - or ChangeKlass::None for a parentless object.
    struct ChangeParent {
        ChangeKlass klass = ChangeKlass::None;
        uint8_t slot = 0;
        uint32_t index = 0;
        uint32_t generation = 0;

        friend bool operator==(const ChangeParent &, const ChangeParent &) = default;
    };

    /// @brief One database mutation, recorded by every generated create_/
    /// update_/delete_/set_<klass>_owner call and by note_<klass>_changed(). An update
    /// records the owner before the change and, if it moved, a second
    /// entry with the new one - so a consumer can find everything an edit
    /// affected even after the object (or its owner) is gone.
    struct ChangeLogEntry {
        ChangeKlass klass = ChangeKlass::None;
        ChangeOp op = ChangeOp::UPDATE;
        uint32_t index = 0;
        uint32_t generation = 0;
        ChangeParent parent;
    };

    /// @brief One object create_<klass>() made while a creation journal
    /// was open (Root::open_creation_journal).
    struct CreatedObject {
        ChangeKlass klass = ChangeKlass::None;
        uint32_t index = 0;
        uint32_t generation = 0;
    };

    /// @brief A fixed-capacity ring of the most recent ChangeLogEntries,
    /// addressed by an ever-increasing sequence number - lets a consumer
    /// (e.g. a render stage) update incrementally instead of recomputing
    /// everything after an edit. A consumer remembers end_sequence() and
    /// later asks covers(that) before reading for_each_since(that); if
    /// the ring wrapped past it (a bulk load logs millions of entries) or
    /// saturate() was called, covers() is false and the consumer must
    /// treat everything as changed, unless changed_since() says that the
    /// classes it reads weren't. Allocated on first use.
    class ChangeLog {
    public:
        static constexpr uint64_t kCapacity = 1u << 16;

        uint64_t end_sequence() const { return end_; }

        bool covers(uint64_t since) const {
            return since >= barrier_ && since <= end_ && end_ - since <= kCapacity;
        }

        /// @brief Whether an object of `klass` may have changed since that
        /// sequence number. Known however many changes there were since, so
        /// also when covers() is false; always true across a saturate().
        bool changed_since(ChangeKlass klass, uint64_t since) const {
            return since < barrier_ || since > end_ || last_[static_cast<size_t>(klass)] > since;
        }

        template <typename Fn>
        void for_each_since(uint64_t since, Fn &&fn) const {
            for (uint64_t sequence = since; sequence < end_; ++sequence)
                fn(ring_[sequence % kCapacity]);
        }

        void append(const ChangeLogEntry &entry) {
            if (ring_.empty())
                ring_.resize(kCapacity);
            ring_[end_ % kCapacity] = entry;
            ++end_;
            last_[static_cast<size_t>(entry.klass)] = end_;
        }

        /// @brief Invalidate every earlier sequence number: covers() is
        /// false for all of them from now on.
        void saturate() {
            ++end_;
            barrier_ = end_;
        }

    private:
        std::vector<ChangeLogEntry> ring_;
        // By ChangeKlass: end_sequence() just after its latest entry, 0 without one.
        std::array<uint64_t, static_cast<size_t>(ChangeKlass::None) + 1> last_{};
        uint64_t end_ = 0;
        uint64_t barrier_ = 0;
    };

    /// @brief A retired object: its value and, for each parent field
    /// whose parent keeps an ordered child list, its position there
    /// (kNotListed if it wasn't in it) - what Root::restore() needs to put
    /// it back exactly as it was.
    template <class T, size_t N>
    struct RetiredObject {
        static constexpr uint32_t kNotListed = UINT32_MAX;
        T data{};
        std::array<uint32_t, N> positions{};
    };
    {%- for klass in schema.get_pool_classes() %}
    using {{klass.name}}Retired = RetiredObject<{{klass.name}}Data, {{klass.list_parent_fields() | length}}>;
    {%- endfor %}

    /// @brief What Root::retire_created() took out: per class, a
    /// retire_batch() result.
    struct RetiredCreated {
    {%- for klass in schema.get_pool_classes() %}
        std::vector<std::pair<{{klass.name}}Id, {{klass.name}}Retired>> {{klass.to_snake_case()}};
    {%- endfor %}
    };

    class Root {
    public:
        /// @brief Which database this is, never 0: what a value saved
        /// outside the Root's owner is kept by, with mutation_version(). An
        /// address can't tell, since a new Root may take a deleted one's.
        uint64_t serial() const { return serial_.value(); }

        /// @brief Monotonic counter bumped by every bump_mutation_version()
        /// call - a cheap way for a caller (e.g. a render pipeline's own
        /// cache key) to tell whether *any* database content has changed
        /// since it last checked, without needing per-field/per-class
        /// change tracking. Mirrors LeHandle::selection_version()'s existing
        /// pattern (see api/le_handle.hpp) for the same reason: a hand-written,
        /// domain-specific mutation site (e.g. api.cpp's own CRUD
        /// functions) calls bump_mutation_version()
        /// explicitly, since not every mutation goes through a generated
        /// create_x/update_x/delete_x (e.g. appending to a plain list
        /// field via a mutable get_x() pointer never does) - this Root
        /// method only tracks the counter itself, not when to bump it.
        uint64_t mutation_version() const { return mutation_version_; }

        /// @brief Bump the counter returned by mutation_version(). Call
        /// once per logical mutation (not once per internal step of a
        /// multi-step one) after the database content actually changed.
        void bump_mutation_version() { ++mutation_version_; }

        /// @brief Every recent mutation (ChangeLog's own doc comment).
        const ChangeLog &change_log() const { return change_log_; }

        /// @brief The lookup indexes (child lists, by-name maps), read-only.
        const Index &index() const { return index_; }

        /// @brief Mark everything as changed - for a bulk mutation that
        /// bypasses the generated create_/update_/delete_ calls.
        void saturate_change_log() { change_log_.saturate(); }

        /// @brief While paused, create_/update_/delete_ log nothing - for a
        /// batch that logs one log_bulk_change() instead.
        void pause_change_log(bool paused) { change_log_paused_ = paused; }

        /// @brief Log that many objects of `klass` changed (ChangeOp::BULK).
        void log_bulk_change(ChangeKlass klass) {
            change_log_.append(ChangeLogEntry{.klass = klass, .op = ChangeOp::BULK, .index = 0, .generation = 0, .parent = {}});
        }

        /// @brief Append every object create_<klass>() makes to `journal`
        /// (nullptr: stop), so a failed bulk operation can delete what it
        /// made. 12 bytes per object, nothing while closed.
        void open_creation_journal(std::vector<CreatedObject> *journal) { creation_journal_ = journal; }

        /// @brief The open creation journal, or nullptr.
        std::vector<CreatedObject> *creation_journal() const { return creation_journal_; }
{{ common_ops(schema, false) }}

    {%- for klass in schema.get_pool_classes() %}
{{ class_ops(klass, false) }}

        /// @brief Get mutable {{klass.name}}Data from a {{klass.name}}Id
        {{klass.name}}Data* get_{{klass.to_snake_case()}}({{klass.name}}Id id) { return {{klass.to_snake_case()}}_.get(id); }

        /// @brief Get immutable {{klass.name}}Data from a {{klass.name}}Id
        const {{klass.name}}Data* get_{{klass.to_snake_case()}}({{klass.name}}Id id) const { return {{klass.to_snake_case()}}_.get(id); }

        /// @brief Get all {{klass.name}}Ids
        const std::vector<{{klass.name}}Id> get_{{klass.to_snake_case()}}_ids() const { return {{klass.to_snake_case()}}_.ids(); }

        /// @brief Test if {{klass.name}} pool is empty
        bool is_{{klass.to_snake_case()}}_empty() { return {{klass.to_snake_case()}}_.is_empty(); }

        /// @brief Clear all data from {{klass.name}} pool
        void clear_{{klass.to_snake_case()}}() { change_log_.saturate(); return {{klass.to_snake_case()}}_.clear(); }

        /// @brief How many live {{klass.name}} objects there are.
        uint64_t get_{{klass.to_snake_case()}}_size() const { return {{klass.to_snake_case()}}_.size(); }

        /// @brief Iterate through {{klass.name}}Ids
        template <typename Fn>
        void for_each_{{klass.to_snake_case()}}_id(Fn&& fn) const {
            return {{klass.to_snake_case()}}_.for_each_id(fn);
        }

        /// @brief Collect every {{klass.name}}Id whose data satisfies
        /// `predicate(root, id, data) -> bool`. A linear scan - no
        /// index-fast-path, correctness first. Not domain-specific:
        /// filter-expression parsing/evaluation is hand-written elsewhere
        /// (get_{{klass.to_snake_case()}}_field()/match_{{klass.to_snake_case()}}_hop() in
        /// {{klass.to_snake_case()}}.hpp supply the per-field metadata that
        /// evaluator needs) - this just wraps for_each_{{klass.to_snake_case()}}_id()
        /// with a generic predicate callback.
        template <typename Predicate>
        std::vector<{{klass.name}}Id> search_{{klass.to_snake_case()}}(Predicate&& predicate) const {
            std::vector<{{klass.name}}Id> results;
            for_each_{{klass.to_snake_case()}}_id([&]({{klass.name}}Id id) {
                if (predicate(*this, id, *{{klass.to_snake_case()}}_.get(id))) {
                    results.push_back(id);
                }
            });
            return results;
        }

        {%- for field in klass.get_ordered_fields() %}
            {%- if field.is_child and field.is_reference() %}
                {%- if field.is_list %}
        /// @brief Get {{field.name}} {{field.type}}Ids for the specified {{klass.name}}Id
        const std::vector<{{field.type}}Id>& get_{{klass.to_snake_case()}}_{{field.name}}({{klass.name}}Id id) const {
            static const std::vector<{{field.type}}Id> empty;
            auto it = index_.{{klass.to_snake_case()}}_{{field.name}}.find(id);
            return it == index_.{{klass.to_snake_case()}}_{{field.name}}.end() ? empty : it->second;
        }
                {%- else %}
        /// @brief Get {{field.name}} {{field.type}}Id for the specified {{klass.name}}Id
        const {{field.type}}Id get_{{klass.to_snake_case()}}_{{field.name}}({{klass.name}}Id id) const {
            static const {{field.type}}Id empty;
            auto entry = index_.{{klass.to_snake_case()}}_{{field.name}}.find(id);
            if (entry == index_.{{klass.to_snake_case()}}_{{field.name}}.end())
                return empty;
            return entry->second;
        }
                {%- endif %}
            {%- elif field.index and field.unique_per_parent %}
        /// @brief Get the {{klass.name}}Id for the specified {{field.name}},
        /// scoped to one {{klass.get_parent_field().type}}Id sibling group
        /// (unique_per_parent - {{field.name}} is only unique within one
        /// {{klass.get_parent_field().type}}, not globally).
        {{klass.name}}Id get_{{klass.to_snake_case()}}_by_{{field.name}}({{klass.get_parent_field().type}}Id {{klass.get_parent_field().name}}, const {{field.get_cpp_type()}}& {{field.name}}) const {
            auto parent_it = index_.{{klass.to_snake_case()}}_by_{{field.name}}.find({{klass.get_parent_field().name}});
            if (parent_it == index_.{{klass.to_snake_case()}}_by_{{field.name}}.end())
                return {{klass.name}}Id{};
            auto it = parent_it->second.find({{field.name}});
            return it == parent_it->second.end() ? {{klass.name}}Id{} : it->second;
        }
            {%- elif field.index %}
        /// @brief Get {{klass.name}}Ids for the specified {{field.name}}
        {{klass.name}}Id get_{{klass.to_snake_case()}}_by_{{field.name}}(const {{field.get_cpp_type()}}& {{field.name}}) const {
            auto it = index_.{{klass.to_snake_case()}}_by_{{field.name}}.find({{field.name}});
            return it == index_.{{klass.to_snake_case()}}_by_{{field.name}}.end() ? {{klass.name}}Id{} : it->second;
        }
            {%- endif %}
        {%- endfor %}
    {%- endfor %}

        /// @brief Direct pool access - for the native file format
        /// (src/io/native_format.cpp) only, which saves pools as-is and loads them
        /// with Pool::load_dense() followed by rebuild_indexes(). Anything
        /// else must go through the generated create_/update_/delete_
        /// calls, which keep the indexes and the change log in step.
    {%- for klass in schema.get_pool_classes() %}
        Pool<{{klass.name}}Data, {{klass.name}}Id>& pool_{{klass.to_snake_case()}}() { return {{klass.to_snake_case()}}_; }
        const Pool<{{klass.name}}Data, {{klass.name}}Id>& pool_{{klass.to_snake_case()}}() const { return {{klass.to_snake_case()}}_; }
    {%- endfor %}
{{ whole_root_ops(schema, false) }}

    private:
        // `id`'s place in a child list, or end(): the last child checked
        // first, then a scan from the front.
        template <class IdT>
        static typename std::vector<IdT>::iterator find_child_(std::vector<IdT>& list, IdT id) {
            if (!list.empty() && list.back() == id)
                return list.end() - 1;
            return std::find(list.begin(), list.end(), id);
        }

        // Inserts `id` into a child list at `position`, or appends it if
        // there's none or the list is shorter.
        template <class IdT>
        static void insert_child_(std::vector<IdT>& list, IdT id, uint32_t position) {
            if (position < list.size())
                list.insert(list.begin() + position, id);
            else
                list.push_back(id);
        }

        // Drops every child named in `entry` from each of `parents`' lists,
        // one pass per list, recording where it was as position
        // `position_index` of its `retired` entry.
        template <class ParentIdT, class IdT, class RetiredT>
        static void unlist_batch_(std::unordered_map<ParentIdT, std::vector<IdT>>& lists, std::vector<ParentIdT>& parents,
                                  const std::unordered_map<IdT, size_t>& entry, std::vector<std::pair<IdT, RetiredT>>& retired,
                                  size_t position_index) {
            std::ranges::sort(parents);
            parents.erase(std::unique(parents.begin(), parents.end()), parents.end());
            for (const ParentIdT parent : parents) {
                auto it = lists.find(parent);
                if (it == lists.end()) continue;
                std::vector<IdT>& list = it->second;
                size_t kept = 0;
                for (size_t i = 0; i < list.size(); ++i) {
                    const auto found = entry.find(list[i]);
                    if (found == entry.end())
                        list[kept++] = list[i];
                    else
                        retired[found->second].second.positions[position_index] = static_cast<uint32_t>(i);
                }
                list.resize(kept);
            }
        }

        // Puts each (parent, position, child) back into its parent's list,
        // one merge per list. Positions are indices in the list as it was
        // before the batch left it, so ascending order restores it exactly;
        // one past the end appends, like insert_child_.
        template <class ParentIdT, class IdT>
        static void relist_batch_(std::unordered_map<ParentIdT, std::vector<IdT>>& lists,
                                  std::vector<std::tuple<ParentIdT, uint32_t, IdT>>& inserts) {
            std::ranges::sort(inserts, {}, [](const auto& t) { return std::pair(std::get<0>(t), std::get<1>(t)); });
            for (size_t begin = 0; begin < inserts.size();) {
                const ParentIdT parent = std::get<0>(inserts[begin]);
                size_t end = begin;
                while (end < inserts.size() && std::get<0>(inserts[end]) == parent)
                    ++end;
                std::vector<IdT>& list = lists[parent];
                std::vector<IdT> merged;
                merged.reserve(list.size() + (end - begin));
                size_t from = 0;
                for (size_t k = begin; k < end; ++k) {
                    while (merged.size() < std::get<1>(inserts[k]) && from < list.size())
                        merged.push_back(list[from++]);
                    merged.push_back(std::get<2>(inserts[k]));
                }
                merged.insert(merged.end(), list.begin() + static_cast<std::ptrdiff_t>(from), list.end());
                list = std::move(merged);
                begin = end;
            }
        }

    {%- for klass in schema.get_pool_classes() %}
{{ class_private_ops(klass, false) }}
    {%- endfor %}

        template <typename IdT>
        void log_change_(ChangeKlass klass, ChangeOp op, IdT id, ChangeParent parent) {
            if (change_log_paused_)
                return;
            change_log_.append(ChangeLogEntry{.klass = klass, .op = op, .index = id.index, .generation = id.generation, .parent = parent});
        }

    {%- for klass in schema.get_pool_classes() %}
        static ChangeParent change_parent_({{klass.name}}Id, [[maybe_unused]] const {{klass.name}}Data &d) {
        {%- for field in klass.get_parent_fields() %}
            if (d.{{field.accessor}}.valid())
                return ChangeParent{.klass = ChangeKlass::{{field.type}}, .slot = {{loop.index0}}, .index = d.{{field.accessor}}.index, .generation = d.{{field.accessor}}.generation};
        {%- endfor %}
            return {};
        }
    {%- endfor %}

        ChangeLog change_log_;
        bool change_log_paused_ = false;
        std::vector<CreatedObject> *creation_journal_ = nullptr;
        uint64_t mutation_version_ = 0;
        RootSerial serial_;
    {%- for klass in schema.get_pool_classes() %}
        Pool<{{klass.name}}Data, {{klass.name}}Id> {{klass.to_snake_case()}}_;
    {%- endfor %}
        Index index_;
    };

    /// @brief Saturates `root`'s change log when it goes out of scope -
    /// for a bulk operation (a file reader, say) that may write through
    /// mutable get_<klass>() pointers without note_<klass>_changed().
    struct SaturateChangeLogOnExit {
        Root &root;
        ~SaturateChangeLogOnExit() { root.saturate_change_log(); }
    };
}
"""
)

# root.cpp: the members that switch over, or loop through, every class.
SOURCE_COMMON_TEMPLATE = (
    MACROS
    + """
#include "root.hpp"

namespace {{schema.namespace}} {
{{ common_ops(schema, true) }}
{{ whole_root_ops(schema, true) }}
}
"""
)

# root_<n>.cpp: `classes`' own members.
SOURCE_CLASSES_TEMPLATE = (
    MACROS
    + """
#include "root.hpp"

namespace {{schema.namespace}} {
{%- for klass in classes %}
{{ class_ops(klass, true) }}
{{ class_private_ops(klass, true) }}
{%- endfor %}
}
"""
)
