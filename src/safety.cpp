#include "check/safety_detail.hpp"

namespace cppfront_nextgen::safety_detail {

namespace {

// Experiment `use-after-move`: whether a name has been moved from on the
// current path since it was last assigned.
enum class move_state : std::uint8_t { not_moved, maybe_moved, moved };

// A path's facts about the moves of a local or parameter, which the
// experiments `use-after-move` and `linear` follow.
struct move_local final {
    enum mark : std::uint8_t {
        named_return_moves = 1,
        linear = 2,
        // Carrying a move from the previous iteration of a loop.
        carried_move = 4,
    };
    static constexpr std::uint8_t ordered_mark = 0;

    source_span declaration;
    std::string name;
    // The number of loops enclosing the declaration.
    int loop_depth = 0;
    bool named_return = false;
    // A local or parameter whose explicit moves are followed (experiment
    // `use-after-move`): not a scalar, whose move is a copy.
    bool tracks_moves = false;
    move_state moved = move_state::not_moved;
    // The statement that moved it.
    source_span moved_at;
    // While a loop is analyzed again from the state of its next iteration:
    // the statement inside the loop whose move reached this iteration.
    std::optional<source_span> carried;
    // The `@linear` type of a value that must be consumed exactly once, or null.
    const scope_model::entry* linear_type = nullptr;
    // An `inout` or `out` parameter, whose value is the caller's: a linear
    // one must not be left moved from.
    bool borrowed = false;
    // A let-else name, a reference into its value, which only `move` moves.
    bool refers = false;
    // A capture `x$` of the function expression being analyzed, which its
    // closure holds for every call: a linear one is not consumed in the body.
    bool captured = false;

    [[nodiscard]] auto marks() const -> std::uint8_t {
        auto result = std::uint8_t{0};
        if (named_return && tracks_moves) result |= named_return_moves;
        if (linear_type != nullptr) result |= linear;
        if (carried) result |= carried_move;
        return result;
    }
};

using move_map = flow::local_map<move_local>;

// For the moves of a local on one path through a text: `move name` moves
// it, and passing a linear value on consumes it, except in a contract;
// `name = value` and `out name` assign it, and any other use reads it.
struct move_access final {
    int moves = 0;
    int reads = 0;
    bool assigned = false;

    auto operator<=>(const move_access&) const = default;
};

auto add_use(move_access& result, const local_use& use, bool linear, bool contract) -> void {
    if (use.role == mention_role::assigned || use.role == mention_role::out) {
        result.assigned = true;
    }
    else if (linear ? !contract && (use.role == mention_role::moved || use.passes)
                    : use.role == mention_role::moved) {
        ++result.moves;
    }
    else {
        ++result.reads;
    }
}

// The distinct accesses of the paths through a text that `uses` make, from
// the choices at `depth`: the path choosing an alternative of an inspect
// expression makes the uses in its value, its pattern and guard, and possibly
// those in the patterns and guards of the alternatives before it, which may
// have failed before or after them; a path through `&&` or `||` makes the
// uses in its operands up to one where it stops.
auto move_accesses(const std::vector<const local_use*>& uses, bool linear, bool contract,
                   std::size_t depth = 0) -> std::vector<move_access> {
    const auto sum = [](const move_access& a, const move_access& b) {
        return move_access{a.moves + b.moves, a.reads + b.reads, a.assigned || b.assigned};
    };
    auto common = move_access{};
    // The uses in the tests and in the values of each alternative or operand.
    using groups = std::pair<std::vector<const local_use*>, std::vector<const local_use*>>;
    auto nodes = std::map<const expression*, std::map<std::size_t, groups>>{};
    for (const auto* use : uses) {
        if (use->choices.size() == depth) {
            add_use(common, *use, linear, contract);
        }
        else {
            const auto& [node, index] = use->choices[depth];
            auto& group = nodes[node][index];
            (use->in_values[depth] ? group.second : group.first).push_back(use);
        }
    }
    const auto accesses = [&](const std::vector<const local_use*>& group) {
        return group.empty() ? std::vector<move_access>{{}}
                             : move_accesses(group, linear, contract, depth + 1);
    };
    auto result = std::vector<move_access>{common};
    for (const auto& [node, operands] : nodes) {
        const auto inspect = node->kind == expression_kind::inspect;
        auto choices = std::set<move_access>{};
        // The accesses of the tests of the alternatives, or of the operands, passed so far.
        auto reached = std::set<move_access>{move_access{}};
        for (auto index = std::size_t{0}; index < node->children.size(); ++index) {
            if (inspect ? node->children[index].kind != expression_kind::alternative
                        : index == 0) {
                continue;
            }
            // A chain of `&&` or `||` may stop before each later operand.
            if (!inspect) choices.insert(reached.begin(), reached.end());
            const auto found = operands.find(index);
            const auto tests = found == operands.end() ? accesses({})
                                                       : accesses(found->second.first);
            const auto values = found == operands.end() ? accesses({})
                                                        : accesses(found->second.second);
            auto next = inspect ? reached : std::set<move_access>{};
            for (const auto& before : reached) {
                for (const auto& test : tests) {
                    next.insert(sum(before, test));
                    if (!inspect) continue;
                    for (const auto& value : values) choices.insert(sum(sum(before, test), value));
                }
            }
            reached = std::move(next);
        }
        if (!inspect) choices.insert(reached.begin(), reached.end());
        auto combined = std::set<move_access>{};
        for (const auto& path : result) {
            for (const auto& choice : choices) {
                combined.insert({path.moves + choice.moves, path.reads + choice.reads,
                                 path.assigned || choice.assigned});
            }
        }
        result.assign(combined.begin(), combined.end());
    }
    return result;
}

// Joins the move state of another path into `result`.
auto merge_moves(move_local& result, const move_local& other) -> void {
    if (result.moved == move_state::not_moved) result.moved_at = other.moved_at;
    if (result.moved != other.moved) result.moved = move_state::maybe_moved;
}

auto same_position(const source_span& left, const source_span& right) -> bool {
    return left.begin.line == right.begin.line && left.begin.column == right.begin.column;
}

// What the let-else name `entry` refers into, by the name its value leads
// with: an object the function owns (a temporary, a local, or a `copy`,
// `move` or `forward` parameter), a const one (an `in` parameter, `this`
// included), or another the function does not own, such as a dereferenced
// pointer's. A local that refers into another object, a let-else name, a
// condition binding or a reference, refers into what that object is.
enum class let_else_referent : std::uint8_t { owned, constant, borrowed };

auto let_else_referent_of(const scope_entry& entry, const scope_model& scopes)
    -> let_else_referent {
    const auto& declaring = *entry.declaring_statement;
    const auto& tree = let_else_initializer(declaring)->tree();
    const auto* value = &tree.root.children.front().children[0];
    while (value->kind == expression_kind::member || value->kind == expression_kind::subscript ||
           (value->kind == expression_kind::postfix && tree.tokens[value->op].text != "*") ||
           (value->kind == expression_kind::group && value->children.size() == 1)) {
        value = &value->children.front();
    }
    if (value->kind == expression_kind::postfix) return let_else_referent::borrowed;
    if (value->kind != expression_kind::name) return let_else_referent::owned;
    auto name = tree.tokens[value->first].text;
    const auto* found = scopes.lookup(name, scopes.at(declaring));
    for (const auto* from = &entry; found != nullptr && found != from &&
             found->kind == scope_model::entry_kind::object &&
             found->declared_parameter == nullptr && found->declaring_statement != nullptr &&
             !found->is_static_or_alias && !(name = bound_name(*found, scopes)).empty();) {
        from = found;
        found = scopes.lookup(name, scopes.at(*found->declaring_statement));
    }
    if (found == nullptr) {
        return name == "this" ? let_else_referent::borrowed : let_else_referent::owned;
    }
    if (const auto* parameter = found->declared_parameter) {
        if (is_this_parameter(*parameter) || parameter->passing == passing_style::in) {
            return let_else_referent::constant;
        }
        return parameter->passing == passing_style::inout ||
                parameter->passing == passing_style::out
            ? let_else_referent::borrowed : let_else_referent::owned;
    }
    return found->kind == scope_model::entry_kind::object &&
            found->declaring_statement != nullptr && !found->is_static_or_alias
        ? let_else_referent::owned : let_else_referent::borrowed;
}

// Whether a capture copies the object `name` names whole, `that$` or `(that)$`.
auto captures_whole(const parsed_expression& capture, std::string_view name) -> bool {
    const auto& tree = capture.tree();
    const auto* whole = whole_expression(tree);
    return whole != nullptr && is_single_name(*whole) && tree.tokens[whole->first].text == name;
}

}  // namespace

// The span of `value`, a mention in `text`: a capture's in the capture, and
// one in an interpolation in it.
auto mention_span(const parsed_expression& text, const mention& value, source_span fallback)
    -> source_span {
    if (value.capture != nullptr) return token_span(*value.capture, value.token, fallback);
    return interpolated_span(text, value.path)
        .value_or(token_span(text, value.path.front(), fallback));
}

namespace {

// A path's facts for the flow analyses.
struct flow_facts final {
    flow::definite_init::locals init;
    move_map moves;
};

// What the flow analyses know about the function being analyzed, which the
// contexts that run the defers on a throw and that analyze a loop again lack.
struct function_flow_data final {
    // The locals the postconditions read where they are checked, after every
    // return, each with its first mention there.
    std::vector<std::pair<const scope_entry*, source_span>> postcondition_reads;
    // A constructor's leading member statements `m = x;`, which initialize `m`.
    std::set<statement_id> member_initializations;
    // Its result is a reference, `-> forward T`.
    bool forwards = false;
};

using flow_context = flow::walk_context<flow_facts, function_flow_data>;

// A diagnostic of the flow analysis about a local, keyed by a code and a
// position, which is reported once.
using flow_report = std::tuple<const scope_entry*, std::string_view, std::uint32_t, std::uint32_t>;

// The flow analyses of one function body, a client of `flow::forward_analysis`:
// definite initialization (`flow::definite_init`), the sequencing of `++`,
// `--` and `out` arguments, and the experiments `use-after-move` and
// `linear`, which follow moves.
class flow_analyses final {
public:
    using facts = flow_facts;
    using function_data = function_flow_data;
    using walk = flow::forward_analysis<flow_analyses>;
    using path = flow::path_state<flow_facts>;

    flow_analyses(initialization_plan& plan, const scope_model& scopes,
                  const std::vector<function_expression>& expressions,
                  const known_callees& callees, bool use_after_move, bool try_operator,
                  const std::set<symbol_id>& linear_types)
        : init_{plan, scopes}, scopes_{scopes}, expressions_{expressions}, callees_{callees},
          use_after_move_{use_after_move}, try_operator_{try_operator},
          linear_types_{linear_types} {}

    auto join(const facts& before, const std::vector<const path*>& paths) const -> facts {
        auto init = flow::definite_init::paths{};
        auto moves = std::vector<flow::path_locals<move_local>>{};
        for (const auto* path : paths) {
            init.push_back({&path->facts.init, path->leaves});
            moves.push_back({&path->facts.moves, path->leaves});
        }
        return {flow::definite_init::join(before.init, init), join_moves(before.moves, moves)};
    }

    auto declare(facts& facts, const scope_entry& entry, int loop_depth) const -> void {
        init_.declare(facts.init, entry, loop_depth);
        declare_moves(facts.moves, entry, loop_depth);
    }

    // Analyzes `text`, which `statement` evaluates at `point`, in the order of
    // `flow::evaluation_groups`.
    auto evaluate(walk& walk, const statement& statement, const parsed_expression& text,
                  path& state, const flow_context& context, int loop_depth, flow::text_kind kind,
                  scope_point point) -> void {
        auto uses = uses_of_locals(text, state.facts, context, point,
                                   kind == flow::text_kind::initializer &&
                                       !initializes_reference(statement) &&
                                       !(statement.kind == statement_kind::return_statement &&
                                         returns_reference(state.facts, returned_name(text, point), context)),
                                   loop_depth,
                                   context.function != nullptr &&
                                       context.function->member_initializations.contains(
                                           statement.id));
        for (const auto& [entry, local_uses] : uses) {
            report_unsequenced(*entry, local_uses, text, statement.span, context);
        }
        const auto groups = flow::evaluation_groups(text, std::move(uses), try_operator_);
        for (auto index = std::size_t{0}; index < groups.size(); ++index) {
            analyze_moves(text, statement.span, groups[index], state.facts, context);
            init_.analyze(statement, text, groups[index], state.facts.init, *context.diagnostics,
                          loop_depth, kind, point);
            if (index + 1 < groups.size()) walk.exit_early(state, statement.span, context);
        }
    }

    // Reports a read in `texts`, the texts of a contract, of a deferred local
    // that is not yet initialized. A contract may not be evaluated, so its `out`
    // arguments do not initialize, and its mentions never consume a linear value.
    auto contract(walk& walk, const statement& statement,
                  const std::vector<const parsed_expression*>& texts, path& state,
                  const flow_context& context) -> void {
        const auto point = scopes_.at(statement);
        // The first read of each local.
        auto reads = std::map<const scope_entry*, source_span>{};
        for (const auto* text : texts) {
            const auto uses = uses_of_locals(*text, state.facts, context, point, false);
            analyze_text_moves(walk, statement, *text, uses, state, context, true);
            for (const auto& [entry, local_uses] : uses) {
                report_unsequenced(*entry, local_uses, *text, statement.span, context);
                if (const auto read = flow::definite_init::first_read(local_uses, *text,
                                                                      statement.span)) {
                    reads.try_emplace(entry, *read);
                }
            }
        }
        for (const auto& [entry, at] : reads) {
            flow::definite_init::report_read(state.facts.init, entry, at, true,
                                             *context.diagnostics);
        }
    }

    auto outcomes(const statement& statement, const parsed_expression& condition,
                  const facts& entered, facts& when_true, facts& when_false,
                  const flow_context& context) const -> void {
        const auto uses = uses_of_locals(condition, entered, context, scopes_.at(statement),
                                         false);
        flow::definite_init::initialize_on_outcome(condition, uses, entered.init, when_true.init,
                                                   when_false.init);
    }

    static auto branches(facts& before, const facts& first, const facts& second,
                         source_span span, const flow_context& context) -> void {
        flow::definite_init::check_branches(before.init, first.init, second.init, span,
                                            *context.diagnostics);
    }

    auto close_scope(const facts& outer, facts& inner, bool leaves,
                     const flow_context& context) -> void {
        flow::definite_init::close_scope(outer.init, inner.init, leaves, *context.diagnostics);
        for (const auto* entry : move_map::differences(outer.moves, inner.moves)) {
            const auto* local = inner.moves.find(entry);
            if (local == nullptr || outer.moves.contains(entry)) continue;
            // A path that leaves by a jump was checked at the jump.
            if (!leaves) report_unconsumed(*entry, *local, context);
            inner.moves.erase(entry);
        }
    }

    static auto end_path(facts& facts) -> void { flow::definite_init::end_path(facts.init); }

    // The moves made since `before` are possibly made.
    static auto restore(facts& thrown, const facts& before) -> void {
        flow::definite_init::restore(thrown.init, before.init);
        for (const auto* entry : move_map::differences(thrown.moves, before.moves)) {
            const auto* found = before.moves.find(entry);
            if (found == nullptr || !thrown.moves.contains(entry)) continue;
            merge_moves(thrown.moves.edit(entry), *found);
        }
    }

    // A move made in an iteration reaches the next, where a second pass
    // finds its uses.
    auto carry(const facts& before, facts& next) const -> bool {
        if (!follows_moves()) return false;
        auto carries = false;
        // A local the iteration leaves as it was is not carried.
        for (const auto* entry : move_map::differences(before.moves, next.moves)) {
            const auto* entered = before.moves.find(entry);
            if (entered == nullptr) continue;
            const auto& local = next.moves.at(entry);
            if (local.tracks_moves && local.moved != move_state::not_moved &&
                (entered->moved == move_state::not_moved ||
                 !same_position(entered->moved_at, local.moved_at))) {
                auto& carried = next.moves.edit(entry);
                carried.carried = carried.moved_at;
                carries = true;
            }
        }
        return carries;
    }

    static auto leave_loop(facts& path, const facts& before) -> void {
        auto carried = path.moves.marked(move_local::carried_move);
        const auto entered = before.moves.marked(move_local::carried_move);
        carried.insert(carried.end(), entered.begin(), entered.end());
        for (const auto* entry : carried) {
            if (path.moves.contains(entry) && before.moves.contains(entry)) {
                path.moves.edit(entry).carried = before.moves.at(entry).carried;
            }
        }
    }

    auto jump(const facts& facts, int loop_depth, const flow_context& context) -> void {
        report_unconsumed(facts.moves, context, loop_depth);
    }

    // A named return value is read where the function returns.
    auto leaving(facts& facts, source_span at, bool end, const flow_context& context) -> void {
        flow::definite_init::leaving(facts.init, at, end, *context.diagnostics);
        if (follows_moves()) {
            for (const auto* entry : facts.moves.marked(move_local::named_return_moves)) {
                report_moved_use(*entry, facts.moves.at(entry), at, false, context);
            }
        }
    }

    // The postconditions read the locals they name, `return name;` consumes
    // `returned_name`, unless it returns a reference to the caller's object,
    // and each linear value must have been consumed. The
    // defers see the name intact, since such a return copies a name a defer
    // mentions.
    auto left(facts& facts, source_span at, bool end, const scope_entry* returned_name,
              const flow_context& context) -> void {
        if (context.function != nullptr && follows_moves()) {
            for (const auto& [entry, mention] : context.function->postcondition_reads) {
                const auto* found = facts.moves.find(entry);
                if (found != nullptr && found->tracks_moves) {
                    report_moved_use(*entry, *found, mention, false, context);
                }
            }
        }
        flow::definite_init::left(facts.init, at, end, *context.diagnostics);
        if (const auto* found = facts.moves.find(returned_name);
            found != nullptr && found->tracks_moves && !returns_reference(facts, returned_name, context)) {
            auto& local = facts.moves.edit(returned_name);
            local.moved = move_state::moved;
            local.moved_at = at;
        }
        report_unconsumed(facts.moves, context, 0);
    }

    // Whether returning `name` returns a reference to the caller's object, an
    // `inout` or `out` parameter.
    [[nodiscard]] static auto returns_reference(const facts& facts, const scope_entry* name,
                                                const flow_context& context) -> bool {
        const auto* found = facts.moves.find(name);
        return found != nullptr && found->borrowed && context.function != nullptr &&
            context.function->forwards;
    }

    // Whether `value` declares a local of a reference type, `r: cpp1_ref<T> = x`.
    [[nodiscard]] auto declares_reference(const statement& value) const -> bool {
        const auto* form = std::get_if<statement::declaration_form>(&value.form);
        return form != nullptr && form->declaration &&
            is_reference_type(form->declaration->type, scopes_, scopes_.at(value));
    }

    // Whether the local that `value` declares refers to its initializer: one
    // of a reference type, or of another type than the initializer's, whose
    // constructors all take it `in` or `inout`.
    [[nodiscard]] auto initializes_reference(const statement& value) const -> bool {
        if (declares_reference(value)) return true;
        const auto* form = std::get_if<statement::declaration_form>(&value.form);
        if (form == nullptr || !form->declaration || form->declaration->type.is_wildcard()) return false;
        const auto& types = callees_.types();
        const auto at = scopes_.at(value);
        const auto constructed = known_type{form->declaration->type, at};
        const auto* entry = returned_name(form->declaration->initializer, at);
        const auto type = entry != nullptr ? types.type_of(*entry) : std::nullopt;
        if (!type || types.declared_type(*type) == types.declared_type(constructed)) return false;
        auto candidates = types.constructors(constructed, 1);
        std::erase_if(candidates.functions, [](const ir_declaration* function) {
            using enum ir_declaration::special_member_kind;
            return function->special_member == copy_constructor ||
                function->special_member == move_constructor;
        });
        return !candidates.functions.empty() &&
            candidates.all_bind(1, [](const parameter& found) {
                return found.passing == passing_style::in || found.passing == passing_style::inout;
            });
    }

    auto stops(const parsed_expression& text, scope_point point) const -> bool {
        return calls_no_return(text.tree(), callees_.types().no_return_functions(),
                               [&](std::string name) { return cpp1_callee(name, point); });
    }

    auto returned_name(const parsed_expression& text, scope_point point) const
        -> const scope_entry* {
        const auto* value = whole_expression(text.tree());
        return value != nullptr && is_single_name(*value)
            ? callees_.types().name_at(text.tree(), value->first, point) : nullptr;
    }

    // Reports a read of an `out` parameter or named return value in what the
    // function evaluates on entry: a precondition, checked before the named
    // return values are initialized, and the `x$` captures of a postcondition,
    // taken after.
    auto check_entry_contracts(const ir_declaration& declaration, path& state,
                               const flow_context& context) -> void {
        auto point = scopes_.inside(declaration.symbol);
        const auto none = statement_list{};
        // The named return values a default initializes.
        auto initialized = std::vector<const scope_entry*>{};
        for (const auto& statement : declaration.function_statements
                                         ? declaration.function_statements->statements : none) {
            const auto* form = std::get_if<statement::declaration_form>(&statement->form);
            if (form == nullptr || !form->declaration || !form->declaration->is_named_return) break;
            if (const auto* entry = scopes_.declared_by(*statement)) {
                declare(state.facts, *entry, 0);
                if (state.facts.init.at(entry).initialization ==
                    flow::initialization_state::initialized) {
                    flow::definite_init::set_deferred(state.facts.init, entry, true);
                    initialized.push_back(entry);
                }
            }
            point = scopes_.at(*statement);
        }
        auto ordered = std::vector<const function_contract*>{};
        for (const auto& contract : declaration.contracts) {
            if (!contract.is_post) ordered.push_back(&contract);
        }
        const auto preconditions = ordered.size();
        for (const auto& contract : declaration.contracts) {
            if (contract.is_post) ordered.push_back(&contract);
        }
        const auto initialize = [&] {
            for (const auto* entry : initialized) {
                flow::definite_init::set_deferred(state.facts.init, entry, false);
            }
        };
        for (std::size_t index = 0; index < ordered.size(); ++index) {
            if (index == preconditions) initialize();
            const auto& contract = *ordered[index];
            if (contract.group == "unevaluated") continue;
            auto texts = std::vector<const parsed_expression*>{};
            if (contract.is_post) {
                for (const auto& capture : contract.captures) texts.push_back(&capture.expression);
            }
            else {
                texts = {&contract.condition, &contract.message};
                for (const auto& flag : contract.flags) texts.push_back(&flag);
            }
            const auto group = contract_group_text(contract);
            texts.push_back(&group);
            for (const auto* text : texts) {
                for (const auto& [entry, uses] :
                     uses_of_locals(*text, state.facts, context, point, false)) {
                    report_unsequenced(*entry, uses, *text, declaration.span, context);
                    if (const auto read = flow::definite_init::first_read(uses, *text,
                                                                          declaration.span)) {
                        flow::definite_init::report_read(state.facts.init, entry, *read, false,
                                                         *context.diagnostics);
                    }
                }
            }
        }
        if (preconditions == ordered.size()) initialize();
    }

    // The locals of `state` that the checked postconditions of `declaration`
    // read, apart from their captures, each with its first mention.
    auto postcondition_reads(const ir_declaration& declaration, const facts& facts,
                             const flow_context& context) const
        -> std::vector<std::pair<const scope_entry*, source_span>> {
        auto result = std::vector<std::pair<const scope_entry*, source_span>>{};
        const auto point = scopes_.inside(declaration.symbol);
        for (const auto& contract : declaration.contracts) {
            if (!contract.is_post || contract.group == "unevaluated") continue;
            const auto group = contract_group_text(contract);
            auto texts = std::vector<const parsed_expression*>{&contract.condition,
                                                               &contract.message, &group};
            for (const auto& flag : contract.flags) texts.push_back(&flag);
            for (const auto* text : texts) {
                for (const auto& [entry, uses] :
                     uses_of_locals(*text, facts, context, point, false)) {
                    if (std::none_of(result.begin(), result.end(),
                                     [&](const auto& read) { return read.first == entry; })) {
                        result.emplace_back(entry, uses.front().where().value_or(
                            token_span(*text, uses.front().token, declaration.span)));
                    }
                }
            }
        }
        return result;
    }

    // An expression body, evaluated once, initializes the `out` parameters it
    // assigns or passes as `out` arguments on every path, and must not read one
    // before. Unless it throws, it moves as `return body;` does, and returns.
    auto analyze_expression_body(walk& walk, const ir_declaration& declaration, path& state,
                                 const flow_context& context) -> void {
        const auto point = scopes_.inside(declaration.symbol);
        const auto& text = declaration.body;
        const auto& tokens = text.tree().tokens;
        const auto throws = !tokens.empty() && tokens.front().text == "throw";
        const auto at = token_span(text, 0, declaration.span);
        if (follows_moves() && !throws) {
            const auto groups = flow::evaluation_groups(
                text,
                uses_of_locals(text, state.facts, context, point,
                               !returns_reference(state.facts, returned_name(text, point), context)),
                try_operator_);
            for (auto index = std::size_t{0}; index < groups.size(); ++index) {
                analyze_moves(text, at, groups[index], state.facts, context);
                if (index + 1 < groups.size()) walk.exit_early(state, at, context);
            }
        }
        for (const auto& [entry, uses] :
             uses_of_locals(text, state.facts, context, point, false)) {
            report_unsequenced(*entry, uses, text, declaration.span, context);
            flow::definite_init::analyze_expression_body(state.facts.init, entry, uses, text,
                                                         declaration.span, *context.diagnostics);
        }
        // A body that throws needs no `out` parameter initialized.
        if (throws) flow::definite_init::end_path(state.facts.init);
        else if (follows_moves()) {
            walk.leave_function(state, at, context, true, returned_name(text, point));
        }
    }

private:
    flow::definite_init init_;
    const scope_model& scopes_;
    const std::vector<function_expression>& expressions_;
    const known_callees& callees_;
    // Experiment `use-after-move`.
    bool use_after_move_ = false;
    // Experiment `try-operator`, whose `?` may return early.
    bool try_operator_ = false;
    // The `@linear` types declared in the program.
    const std::set<symbol_id>& linear_types_;
    std::set<flow_report> reported_;

    // Whether moves are followed: for every tracked name under experiment
    // `use-after-move`, and for values of `@linear` types under `linear`.
    [[nodiscard]] auto follows_moves() const -> bool {
        return use_after_move_ || !linear_types_.empty();
    }

    // Whether `entry` has no report `code` at `at` yet, which records it.
    // While a loop is analyzed again, only `move-in-loop`, a report of `carried`, is made.
    [[nodiscard]] auto first_report(const scope_entry& entry, std::string_view code,
                                    source_span at, const flow_context& context,
                                    bool carried = false) -> bool {
        return (context.loop_diagnostics == nullptr || carried) &&
            reported_.insert({&entry, code, at.begin.line, at.begin.column}).second;
    }

    static auto join_moves(const move_map& before,
                           const std::vector<flow::path_locals<move_local>>& paths) -> move_map {
        return flow::join_locals(before, paths,
            [](move_local& local, const move_local& found, flow::join_run run) {
                if (!run.reaches) return;
                if (run.first) {
                    local.moved = found.moved;
                    local.moved_at = found.moved_at;
                    local.carried = found.carried;
                }
                else {
                    merge_moves(local, found);
                    if (!local.carried) local.carried = found.carried;
                }
            }).locals;
    }

    // The `@linear` type of the known type of `entry`, or null. `that` is not
    // followed: a move function hands its obligation to `this`.
    auto linear_type_of(const scope_entry& entry) const -> const scope_entry* {
        if (linear_types_.empty() || entry.name == "that") return nullptr;
        const auto& types = callees_.types();
        const auto type = types.type_of(entry);
        const auto* found = type ? types.declared_type(*type) : nullptr;
        return found != nullptr && linear_types_.contains(found->symbol) ? found : nullptr;
    }

    // Declares the moves of the local or parameter `entry` at loop depth
    // `loop_depth`. The moves are followed of one that owns its value or is
    // an `inout` or `out` parameter, when its type is known: under
    // `use-after-move` unless it is a scalar, whose move is a copy, and when
    // it is linear.
    auto declare_moves(move_map& moves, const scope_entry& entry, int loop_depth) const
        -> void {
        const auto* parameter = entry.declared_parameter;
        const auto* form = entry.declaring_statement != nullptr
            ? std::get_if<statement::declaration_form>(&entry.declaring_statement->form)
            : nullptr;
        auto& local = moves.insert(scopes_, entry);
        local.declaration = entry.span;
        local.captured = entry.declared_capture != nullptr;
        local.name = flow::local_name(entry);
        local.loop_depth = loop_depth;
        const auto* destructuring = entry.declaring_statement != nullptr
            ? std::get_if<statement::destructuring_form>(&entry.declaring_statement->form)
            : nullptr;
        local.refers = (form != nullptr && form->is_let_else) ||
            (destructuring != nullptr && destructuring->is_let_else);
        local.named_return = flow::is_named_return(entry);
        // An `in` parameter is a const reference, which a move copies; so is a
        // let-else name into a const value. Only a let-else name into an owned
        // value must be consumed.
        const auto passing = parameter != nullptr ? parameter->passing : passing_style::move;
        const auto referent = local.refers ? let_else_referent_of(entry, scopes_)
                                           : let_else_referent::owned;
        if (entry.is_static_or_alias || passing == passing_style::in ||
            referent == let_else_referent::constant) {
            return;
        }
        if (!local.named_return && referent == let_else_referent::owned &&
            (entry.declaring_statement == nullptr || !declares_reference(*entry.declaring_statement))) {
            local.linear_type = linear_type_of(entry);
        }
        local.borrowed = passing == passing_style::inout || passing == passing_style::out;
        const auto type = callees_.types().type_of(entry);
        local.tracks_moves = local.linear_type != nullptr ||
            (use_after_move_ && type && !known_types::is_scalar(*type));
    }

    // Reports a `@linear` value that a path leaving its scope has not consumed,
    // or for an `inout` or `out` parameter, has left moved from.
    auto report_unconsumed(const scope_entry& entry, const move_local& local,
                           const flow_context& context) -> void {
        if (local.linear_type == nullptr || local.captured ||
            local.moved == (local.borrowed ? move_state::not_moved : move_state::moved) ||
            !first_report(entry, "linear-not-consumed", local.declaration, context)) {
            return;
        }
        context.diagnostics->push_back({"linear-not-consumed", diagnostic_severity::error,
            local.declaration, local.linear_type->name + " " + local.name +
            (local.borrowed ? " is moved from and not reassigned on every path"
                            : " is not consumed on every path")});
    }

    // Reports the `@linear` values declared at `loop_depth` or deeper, whose
    // scope the current path leaves.
    auto report_unconsumed(const move_map& moves, const flow_context& context, int loop_depth)
        -> void {
        for (const auto* entry : moves.marked(move_local::linear)) {
            const auto& local = moves.at(entry);
            if (local.loop_depth >= loop_depth) report_unconsumed(*entry, local, context);
        }
    }

    // The initializer of the local `entry` when it is a for-comprehension over a
    // source that is visibly a range, a view of what the comprehension mentions.
    auto viewing_comprehension(const scope_entry& entry) const -> const parsed_expression* {
        const auto* declaring = entry.declaring_statement;
        const auto* form = declaring != nullptr
            ? std::get_if<statement::declaration_form>(&declaring->form) : nullptr;
        if (form == nullptr || !form->declaration || form->declaration->initializer.empty()) {
            return nullptr;
        }
        const auto& initializer = form->declaration->initializer;
        const auto* range = whole_expression(initializer.tree());
        if (range == nullptr || range->kind != expression_kind::comprehension) return nullptr;
        while (range->kind == expression_kind::comprehension ||
               (range->kind == expression_kind::group && range->children.size() == 1)) {
            range = &range->children.front();
        }
        return callees_.types().is_range(initializer.tree(), *range,
                                                scopes_.at(*declaring))
            ? &initializer : nullptr;
    }

    // The uses in `text` of the locals of `facts` its mentions name at `point`,
    // in declaration order. With `initializer`, the text initializes a value, as
    // a capture `x$` initializes the capture, and so does the right operand of a
    // constructor's leading member statement `m = x;` with `member_initialization`,
    // or of the first assignment `d = x;` of a deferred local. At `loop_depth`, a
    // local declared outside the loop has no definite last use, and a let-else
    // name's last use leaves it a reference.
    auto uses_of_locals(const parsed_expression& text, const facts& facts,
                        const flow_context& context, scope_point point, bool initializer,
                        int loop_depth = 0, bool member_initialization = false) const
        -> local_uses {
        auto result = local_uses{};
        const auto* initialized = [&]() -> const expression* {
            const auto* whole = whole_expression(text.tree());
            if (initializer || whole == nullptr || whole->kind != expression_kind::assignment ||
                text.tree().tokens[whole->op].text != "=" || whole->children.size() != 2) {
                return nullptr;
            }
            // The value, `x` or `(x)`, as for an initializer.
            const auto* value = &whole->children.back();
            while (value->kind == expression_kind::group && value->children.size() == 1 &&
                   !is_list_group(text.tree().tokens, *value)) {
                value = &value->children.front();
            }
            const auto& target = whole->children.front();
            const auto* entry = is_single_name(target)
                ? callees_.types().name_at(text.tree(), target.first, point) : nullptr;
            if (member_initialization) {
                return entry != nullptr && is_reference_type(entry->type, scopes_, entry->point())
                    ? nullptr : value;
            }
            return entry != nullptr && facts.init.contains(entry) &&
                    facts.init.at(entry).initialization == flow::initialization_state::uninitialized
                ? value : nullptr;
        }();
        for_each_mention(text.tree(), scopes_, [&](const mention& value) {
            if (value.compile_time || value.function_name) return;
            const auto* entry = callees_.types().name_at(*value.text, value.token, point);
            auto captured = std::optional<source_span>{};
            if (value.capture != nullptr) {
                if (const auto begin = value.capture->position_of(value.token)) {
                    auto end = *begin;
                    end.column += static_cast<std::uint32_t>(value.name().size());
                    captured = source_span{*begin, end};
                }
            }
            if (entry == nullptr || !facts.moves.contains(entry)) return;
            auto passes = false;
            if (facts.moves.at(entry).linear_type != nullptr) {
                const auto* whole = whole_expression(*value.text);
                passes = whole != nullptr && whole->first == value.token &&
                    is_single_name(*whole) &&
                    (value.capture || (initializer && value.text == &text.tree()));
                passes = passes || (initialized != nullptr && value.text == &text.tree() &&
                                    is_single_name(*initialized) &&
                                    initialized->first == value.token);
                if (!passes) passes = callees_.passes_by_value(value, point);
            }
            auto& use = result[entry].emplace_back(
                local_use{value.role, value.path.front(), passes});
            use.path = value.path;
            use.unmoved = passes && value.role != mention_role::moved &&
                !facts.moves.at(entry).captured &&
                ((context.defer_entry != nullptr && context.defer_entry->moves.contains(entry)) ||
                 loop_depth > facts.moves.at(entry).loop_depth || facts.moves.at(entry).refers);
            flow::locate_use(text.tree(), value.path.front(), use);
            if (value.capture == nullptr && value.path.size() >= 3) use.interpolated = &text;
            use.span = captured;
            // A local that a for-comprehension over a range initializes is a view
            // that reads the locals the comprehension mentions where it is used.
            if (const auto* view = viewing_comprehension(*entry)) {
                const auto at = scopes_.at(*entry->declaring_statement);
                for_each_mention(view->tree(), scopes_, [&](const mention& inner) {
                    const auto* target = callees_.types().name_at(*inner.text, inner.token, at);
                    if (inner.compile_time || target == nullptr || target == entry ||
                        !facts.moves.contains(target)) {
                        return;
                    }
                    auto read = use;
                    read.role = mention_role::read;
                    read.passes = read.unmoved = false;
                    result[target].push_back(std::move(read));
                });
            }
            // A name that refers into a local, a let-else name, a condition
            // binding or a reference, reads that local where it is used.
            for (const auto* from = entry; from->declaring_statement != nullptr;) {
                const auto name = bound_name(*from, scopes_);
                const auto* target = name.empty() ? nullptr
                    : scopes_.lookup(name, scopes_.at(*from->declaring_statement));
                if (target == nullptr || target == from || !facts.moves.contains(target)) break;
                auto read = use;
                read.role = mention_role::read;
                read.passes = read.unmoved = false;
                result[target].push_back(std::move(read));
                from = target;
            }
        }, &expressions_);
        return result;
    }

    // Experiment `use-after-move`: reports a use in `statement` of `local`,
    // moved on some path reaching it, once per move: as `move-in-loop` when the
    // move reached it from the previous iteration of a loop.
    auto report_moved_use(const scope_entry& entry, const move_local& local, source_span at,
                          bool consumes, const flow_context& context) -> void {
        if (local.carried && first_report(entry, "moved-use", *local.carried, context, true)) {
            context.loop_diagnostics->push_back({"move-in-loop", diagnostic_severity::error,
                *local.carried, local.name +
                " is moved inside a loop and is used moved-from on the next iteration"});
        }
        if (local.moved == move_state::not_moved ||
            !first_report(entry, "moved-use", local.moved_at, context)) {
            return;
        }
        const auto line = std::to_string(local.moved_at.begin.line);
        const auto verb = consumes ? std::string{"consumed"} : std::string{"moved"};
        const auto again = consumes ? " and is consumed again here" : " and is used here";
        if (local.moved == move_state::moved) {
            context.diagnostics->push_back({consumes ? "linear-consumed-twice" : "use-after-move",
                diagnostic_severity::error, at,
                local.name + " was " + verb + " on line " + line + again});
        }
        else {
            context.diagnostics->push_back({
                consumes ? "linear-consumed-twice" : "use-after-maybe-move",
                diagnostic_severity::error, at,
                local.name + " may have been " + verb + " on line " + line + again});
        }
    }

    // Experiment `use-after-move`: reports a use of a moved name in `text`, at the
    // name's first mention, and records the moves and assignments the text makes,
    // each at its mention; `at` is the statement, for a mention without a position. A name
    // moved and used again on one path through a statement is reported, unless
    // the use is read before the move (`read_before`). Under `linear`, assigning a
    // linear value that is not consumed drops it.
    auto analyze_moves(const parsed_expression& text, source_span statement_span,
                       const local_uses& uses, facts& facts, const flow_context& context,
                       bool contract = false) -> void {
        if (!follows_moves()) return;
        for (const auto& [entry, local_uses] : uses) {
            if (!facts.moves.at(entry).tracks_moves || local_uses.empty()) continue;
            auto& local = facts.moves.edit(entry);
            const auto linear = local.linear_type != nullptr;
            const auto span_of = [&](const local_use& use) {
                return use.where().value_or(token_span(text, use.token, statement_span));
            };
            const auto at = span_of(*std::ranges::min_element(local_uses, {}, &local_use::token));
            const auto access_of = [&](const local_use& use) {
                auto access = move_access{};
                add_use(access, use, linear, contract);
                return access;
            };
            const auto moving = std::ranges::find_if(local_uses, [&](const local_use& use) {
                return access_of(use).moves > 0;
            });
            const auto moved_at = moving == local_uses.end()
                ? at : span_of(*moving);
            if (linear && local.captured && moving != local_uses.end() &&
                first_report(*entry, "consumed-capture", moved_at, context)) {
                context.diagnostics->push_back({"linear-consumed-twice", diagnostic_severity::error,
                    moved_at, local.name + " is consumed in a function expression, whose body each "
                    "call runs with the same capture - consume the outer value, or take it as a "
                    "parameter"});
            }
            if (std::any_of(local_uses.begin(), local_uses.end(),
                            [](const local_use& use) { return use.unmoved; }) &&
                first_report(*entry, "linear-not-consumed", at, context)) {
                const auto deferred = context.defer_entry != nullptr &&
                    context.defer_entry->moves.contains(entry);
                const auto reason = !deferred && local.refers
                    ? local.name + " refers into its let-else value"
                    : std::string{deferred ? "a defer body" : "a loop"} + " does not move " +
                        local.name + ", which is declared outside it";
                context.diagnostics->push_back({"linear-not-consumed", diagnostic_severity::error,
                    at, reason + ", so passing it on does not consume it - write 'move " +
                        local.name + "'"});
            }
            auto pointers = std::vector<const local_use*>{};
            for (const auto& use : local_uses) pointers.push_back(&use);
            const auto paths = move_accesses(pointers, linear, contract);
            const auto any = [&](const auto& test) {
                return std::any_of(paths.begin(), paths.end(), test);
            };
            const auto moves = any([](const move_access& path) { return path.moves > 0; });
            if (any([](const move_access& path) { return path.moves + path.reads > 0; })) {
                report_moved_use(*entry, local, at, linear && moves, context);
            }
            const auto repeated = std::ranges::find_if(local_uses, [&](const local_use& use) {
                return use.repeated &&
                    (use.role == mention_role::moved || (linear && !contract && use.passes));
            });
            if (repeated != local_uses.end() &&
                first_report(*entry, "same-statement", at, context)) {
                context.diagnostics->push_back({linear ? "linear-consumed-twice" : "move-in-loop",
                    diagnostic_severity::error, at, local.name +
                    (linear ? " is consumed" : " is moved") + " in a comprehension, whose guard "
                    "and value are evaluated once per element"});
            }
            // A move and another use that can both be evaluated, unless the
            // other is read before the move; whether one such use is a move.
            auto conflict = std::optional<bool>{};
            for (const auto& move_use : local_uses) {
                if (access_of(move_use).moves == 0) continue;
                for (const auto& use : local_uses) {
                    const auto access = access_of(use);
                    if (&use == &move_use || access.assigned || flow::exclusive(use, move_use) ||
                        flow::read_before(text.tree(), use.token, move_use.token)) {
                        continue;
                    }
                    conflict = conflict.value_or(false) || access.moves > 0;
                }
            }
            if (conflict && first_report(*entry, "same-statement", at, context)) {
                const auto twice = linear && *conflict;
                context.diagnostics->push_back({twice ? "linear-consumed-twice" : "use-after-move",
                    diagnostic_severity::error, at, local.name +
                    (twice ? " is consumed twice in the same statement"
                           : " is moved and used again in the same statement")});
            }
            if (linear && local.moved != move_state::moved &&
                facts.init.at(entry).initialization == flow::initialization_state::initialized &&
                any([](const move_access& path) { return path.assigned && path.moves == 0; }) &&
                first_report(*entry, "linear-overwritten", at, context)) {
                context.diagnostics->push_back({"linear-not-consumed", diagnostic_severity::error,
                    at, local.linear_type->name + " " + local.name +
                    " is assigned before it is consumed"});
            }
            // The state after the statement joins its paths.
            auto after = std::optional<move_state>{};
            for (const auto& path : paths) {
                const auto state = path.assigned ? move_state::not_moved
                    : path.moves > 0             ? move_state::moved
                                                 : local.moved;
                after = !after || *after == state ? state : move_state::maybe_moved;
            }
            if (any([](const move_access& path) { return path.moves > 0 && !path.assigned; })) {
                local.moved_at = moved_at;
            }
            if (std::all_of(paths.begin(), paths.end(), [](const move_access& path) {
                    return path.assigned || path.moves > 0; })) {
                local.carried.reset();
            }
            local.moved = *after;
        }
    }

    // Records the moves of `uses`, the uses of `text`, which `statement` evaluates.
    auto analyze_text_moves(walk& walk, const statement& statement, const parsed_expression& text,
                            local_uses uses, path& state, const flow_context& context,
                            bool contract) -> void {
        const auto groups = flow::evaluation_groups(text, std::move(uses), try_operator_);
        for (auto index = std::size_t{0}; index < groups.size(); ++index) {
            analyze_moves(text, statement.span, groups[index], state.facts, context, contract);
            if (index + 1 < groups.size()) walk.exit_early(state, statement.span, context);
        }
    }

    // Reports the local `entry` passed as `out` twice in `text`, or
    // incremented or decremented there unsequenced with another use of it.
    auto report_unsequenced(const scope_entry& entry, const std::vector<local_use>& uses,
                            const parsed_expression& text, source_span fallback,
                            const flow_context& context) -> void {
        const auto name = flow::local_name(entry);
        const auto where = [&](const local_use& use) {
            return use.where().value_or(token_span(text, use.token, fallback));
        };
        if (const auto* twice = flow::repeated_out(uses)) {
            const auto at = where(*twice);
            if (first_report(entry, "out-argument-twice", at, context)) {
                context.diagnostics->push_back({"out-argument-twice",
                                                diagnostic_severity::error, at,
                    name + " is passed as 'out' more than once in one expression"});
            }
        }
        const auto [unsequenced, op] = flow::unsequenced_increment(text.tree(), uses);
        if (unsequenced == nullptr) return;
        const auto at = where(*unsequenced);
        if (first_report(entry, "unsequenced-increment", at, context)) {
            context.diagnostics->push_back({"unsequenced-increment", diagnostic_severity::error, at,
                name + " is changed by '" + std::string{op} + "' and used again in one "
                "expression, unsequenced, which is undefined behavior - change it in a statement "
                "of its own"});
        }
    }

    // The name of a called function as Cpp1 code declares it: `name` with a
    // leading namespace alias replaced by the namespace it names, or nothing
    // when it names a declaration of the Cpp2 code.
    auto cpp1_callee(std::string name, scope_point point) const -> std::optional<std::string> {
        const auto* found = scopes_.lookup(name, point);
        if (found != nullptr &&
            scopes_.resolve(*found)->kind != scope_model::entry_kind::using_name) {
            return std::nullopt;
        }
        return scopes_.without_namespace_aliases(std::move(name), point);
    }
};

// types.md: `operator==` returns bool and `operator<=>` an ordering. Every
// comparison function is checked, member or not: `==`, `!=`, `<`, `<=`, `>`
// and `>=` return `bool`, and `<=>` a standard comparison category or a
// deduced type. The declared type is read through the type aliases and
// namespace aliases declared here; a name that Cpp2 code does not declare,
// other than one in `std`, is left to the Cpp1 compiler.
auto comparison_return_error(const ir_declaration& function, const scope_model& scopes)
    -> std::string {
    static constexpr auto boolean = std::array<std::string_view, 6>{
        "operator==", "operator!=", "operator<", "operator<=", "operator>", "operator>="};
    if (function.kind != declaration_kind::function) return {};
    const auto is_boolean =
        std::find(boolean.begin(), boolean.end(), function.name) != boolean.end();
    if (!is_boolean && function.name != "operator<=>") return {};
    const auto form = return_form_of(function);
    const auto message = is_boolean ? function.name + " must return bool"
        : std::string{"operator<=> must return std::strong_ordering, std::weak_ordering, or "
                      "std::partial_ordering"};
    if (is_boolean ? form != return_form::declared
                   : form != return_form::declared && form != return_form::declared_forwarding &&
                         form != return_form::implicit_void) {
        return is_boolean ? message : std::string{};
    }
    if (form != return_form::declared) return message;
    auto type = function.type;
    auto point = scopes.inside(function.symbol);
    for (auto depth = 0; depth < 8 && type.kind == type_kind::name && !type.components.empty();
         ++depth) {
        auto name = std::string{type.is_global ? "::" : ""};
        auto has_arguments = false;
        for (const auto& component : type.components) {
            if (&component != &type.components.front()) name += "::";
            name += component.identifier;
            has_arguments = has_arguments || component.has_arguments;
        }
        const auto* found = scopes.lookup(name, point);
        if (found != nullptr) found = scopes.resolve(*found);
        if (found != nullptr && found->kind == scope_model::entry_kind::type &&
            !found->alias.empty()) {
            // An alias template's arguments are not substituted.
            if (has_arguments) return {};
            point = found->point();
            type = parse_type(found->alias);
            continue;
        }
        if (found != nullptr && found->kind != scope_model::entry_kind::using_name) break;
        name = scopes.without_namespace_aliases(
            found != nullptr ? found->target : std::move(name),
            found != nullptr ? found->point() : point);
        if (name.starts_with("::")) name.erase(0, 2);
        const auto in_std = name.starts_with("std::");
        if (in_std) name.erase(0, 5);
        if (!is_boolean && !has_arguments &&
            (name == "strong_ordering" || name == "weak_ordering" ||
             name == "partial_ordering")) {
            return {};
        }
        return in_std ? message : std::string{};
    }
    // The Cpp1 spelling, which does not depend on the source's spacing.
    if (is_boolean && render_cpp1_type(type, nullptr) == "bool") return {};
    return message;
}

// Whether every path through a function's block body must return a value:
// its result type is written, not deduced, and the body returns a value
// somewhere. `main` returns 0, and named return values are returned at the end.
auto returns_value(const ir_declaration& declaration) -> bool {
    const auto form = return_form_of(declaration);
    if (declaration.is_entry_point || declaration.is_generated ||
        !declaration.named_returns.empty() || !declaration.function_statements ||
        (form != return_form::declared && form != return_form::declared_forwarding)) {
        return false;
    }
    auto found = false;
    ir_detail::visit_statements(declaration.function_statements->statements,
        [&](const statement& value) {
            found = found || (value.kind == statement_kind::return_statement &&
                              !value.as<statement::expression_form>().text.empty());
        });
    return found;
}

// Warns where a member `p.m` of a `move` parameter `p` (including `that`) is
// copied because it is not the last use of `p`: when `p.m` is a whole
// initializer, `=` source or returned value in a user-written function (a call
// argument is not reported, since the callee may not copy), outside a loop
// and a compile-time context, and `m` is not known to have a fundamental, pointer or lvalue reference type
// nor read by a later generated initializer.
class member_copy_checker final {
public:
    member_copy_checker(const scope_model& scopes, const initialization_plan& plan,
                        std::vector<diagnostic>& diagnostics)
        : scopes_{scopes}, plan_{plan}, diagnostics_{diagnostics} {}

    auto check(const ir_declaration& function) -> void {
        if (function.kind != declaration_kind::function || function.is_generated ||
            !function.function_statements) {
            return;
        }
        const auto inside = scopes_.inside(function.symbol);
        for (const auto& parameter : function.parameters) {
            if (parameter.passing != passing_style::move || is_this_parameter(parameter)) continue;
            parameter_ = &parameter;
            that_uses_ = parameter.name == "that" ? plan_.that_last_uses_in(function.symbol)
                                                  : nullptr;
            auto* type = parameter.name == "that" ? scopes_.enclosing_type(inside)
                : parameter.type.is_wildcard() ? nullptr
                : scopes_.lookup(parameter.type.text, inside);
            if (type != nullptr) type = scopes_.resolve(*type);
            type_ = type != nullptr && type->kind == scope_model::entry_kind::type ? type
                                                                                   : nullptr;
            // Moving a member in a leading `member = value;` statement that a later
            // generated initializer copies would leave that copy reading a
            // moved-from value.
            generated_reads_ = {};
            sourced_initializers_.clear();
            if (parameter.name == "that") {
                auto list = std::size_t{0};
                for (const auto* initializers :
                     {&function.member_initializers, &function.that_assignments}) {
                    for (auto position = std::size_t{0}; position < initializers->size();
                         ++position) {
                        const auto& initializer = (*initializers)[position];
                        if (initializer.source) {
                            sourced_initializers_[*initializer.source].emplace_back(list,
                                                                                   position);
                        }
                        else if (!initializer.is_base) {
                            generated_reads_[list][initializer.value] = position;
                        }
                    }
                    ++list;
                }
            }
            check(function.function_statements->statements);
        }
    }

private:
    const scope_model& scopes_;
    const initialization_plan& plan_;
    std::vector<diagnostic>& diagnostics_;
    const parameter* parameter_ = nullptr;
    const last_use_map* that_uses_ = nullptr;
    const scope_model::entry* type_ = nullptr;
    // The last position of each value that a generated initializer reads in
    // the member initializers and in the `that` assignments, and the list and
    // position of each initializer that a leading statement replaces.
    std::array<std::map<std::string, std::size_t, std::less<>>, 2> generated_reads_;
    std::unordered_map<statement_id, std::vector<std::pair<std::size_t, std::size_t>>>
        sourced_initializers_;

    // Whether a generated initializer after one that the statement `id`
    // replaces reads `value`.
    [[nodiscard]] auto read_later(statement_id id, const std::string& value) const -> bool {
        const auto found = sourced_initializers_.find(id);
        return found != sourced_initializers_.end() &&
            std::any_of(found->second.begin(), found->second.end(), [&](const auto& at) {
                const auto last = generated_reads_[at.first].find(value);
                return last != generated_reads_[at.first].end() && last->second > at.second;
            });
    }

    // Moving a read in a loop would leave the member moved-from on the next iteration.
    auto check(const statement_list& statements) -> void {
        for (const auto& value : statements) {
            if (value->kind == statement_kind::while_statement ||
                value->kind == statement_kind::do_statement ||
                value->kind == statement_kind::for_statement) {
                continue;
            }
            check(*value);
            for_each_nested_list(*value, [&](const auto& nested) { check(nested); });
        }
    }

    auto check(const statement& value) -> void {
        switch (value.kind) {
        case statement_kind::expression:
        case statement_kind::discard_statement:
            check_text(value, statement_key(value),
                       value.as<statement::expression_form>().text.tree(), false);
            break;
        case statement_kind::return_statement:
            check_text(value, statement_key(value),
                       value.as<statement::expression_form>().text.tree(), true);
            break;
        case statement_kind::declaration_statement: {
            const auto& form = value.as<statement::declaration_form>();
            if (form.declaration && form.declaration->kind == declaration_kind::object &&
                !form.declaration->is_alias && !form.declaration->initializer.empty()) {
                const auto& initializer = form.declaration->initializer;
                check_text(value, statement_key(value, text_key::part::initializer),
                           initializer.tree(), true);
            }
            break;
        }
        case statement_kind::destructuring_statement:
            check_text(value, statement_key(value, text_key::part::initializer),
                       value.as<statement::destructuring_form>().initializer.tree(), true);
            break;
        case statement_kind::block:
        case statement_kind::try_statement:
        case statement_kind::if_statement:
        case statement_kind::while_statement:
        case statement_kind::do_statement:
        case statement_kind::for_statement:
        case statement_kind::break_statement:
        case statement_kind::continue_statement:
        case statement_kind::using_declaration:
        case statement_kind::contract_statement:
        case statement_kind::defer_statement:
        case statement_kind::unsafe_block:
            break;
        }
    }

    auto check_text(const statement& value, const text_key& key, const expression_text& parsed,
                    bool whole_value) -> void {
        const auto* uses = plan_.last_uses_in(key);
        if (that_uses_ != nullptr) {
            if (const auto found = that_uses_->find(key); found != that_uses_->end()) {
                uses = &found->second;
            }
        }
        const auto& tokens = parsed.tokens;
        const auto visit = [&](const auto& self, const expression& node, bool whole,
                               bool compile_time) -> void {
            if (whole && node.kind == expression_kind::member &&
                is_single_name(node.children[0]) && is_single_name(node.children[1]) &&
                tokens[node.first].text == parameter_->name && !compile_time) {
                const auto& member = tokens[node.children[1].first].text;
                const auto last = uses != nullptr && std::any_of(uses->begin(), uses->end(),
                    [&](const last_use& use) {
                        return use.path.size() == 1 && use.path.front() == node.first &&
                            use.name == parameter_->name;
                    });
                if (!last && !copies_cheaply(member) &&
                    !read_later(value.id, "that." + cpp1_identifier(member))) {
                    report(value, parameter_->name + "." + member);
                }
                return;
            }
            for (auto child = std::size_t{0}; child < node.children.size(); ++child) {
                self(self, node.children[child],
                     node.kind == expression_kind::assignment && child == 1 &&
                         tokens[node.op].text == "=",
                     compile_time || compile_time_child(parsed, node, child));
            }
        };
        if (const auto* whole = whole_value ? whole_expression(parsed) : nullptr) {
            visit(visit, *whole, true, false);
        }
        else {
            for (const auto& child : parsed.root.children) visit(visit, child, false, false);
        }
    }

    // Whether the member `name` of the parameter's type has a fundamental, pointer
    // or lvalue reference type, also through an alias such as `std::size_t`,
    // which a move copies.
    [[nodiscard]] auto copies_cheaply(std::string_view name) const -> bool {
        const auto* member = type_ != nullptr ? scopes_.member(*type_, name) : nullptr;
        if (member == nullptr || member->kind != scope_model::entry_kind::object) return false;
        const auto type = unaliased(member->type, scopes_, member->point());
        const auto& core = type.core();
        return core.kind == type_kind::fundamental || pointer_depth(type) > 0 ||
            (core.kind == type_kind::name && is_standard_integer_alias(core.text)) ||
            (type.kind == type_kind::reference && !type.is_rvalue);
    }

    auto report(const statement& value, const std::string& member) -> void {
        const auto& name = parameter_->name;
        auto message = "'" + member + "' is copied, not moved: only the last use of '" + name +
            "' moves; write '(move " + member + ")' to move it";
        const auto duplicate = std::any_of(diagnostics_.begin(), diagnostics_.end(),
            [&](const diagnostic& issue) {
                return issue.span.begin.line == value.span.begin.line &&
                    issue.span.begin.column == value.span.begin.column &&
                    issue.message == message;
            });
        if (!duplicate) {
            diagnostics_.push_back({"member-copied-not-moved", diagnostic_severity::warning,
                                    value.span, std::move(message)});
        }
    }
};

// The call or typed value `:T = v` that the name at `token` of `tree` is a
// whole argument `move x` of, with that argument's index as
// `mention::argument`; null when there is none.
auto moved_argument_of(const expression_text& tree, std::size_t token)
    -> std::pair<const expression*, std::size_t> {
    const auto moves = [&](const expression& argument) {
        const auto& value = ungrouped(tree.tokens, argument);
        if (value.kind != expression_kind::argument || tree.tokens[value.op].text != "move") {
            return false;
        }
        const auto& name = ungrouped(tree.tokens, value.children.front());
        return is_single_name(name) && name.first == token;
    };
    const auto find = [&](const auto& self, const expression& node)
        -> std::pair<const expression*, std::size_t> {
        if (token < node.first || token >= node.last) return {};
        for (auto index = std::size_t{1};
             node.kind == expression_kind::call && index < node.children.size(); ++index) {
            if (moves(node.children[index])) return {&node, index};
        }
        if (node.kind == expression_kind::typed_value && moves(node.children[1])) {
            return {&node, 1};
        }
        for (const auto& child : node.children) {
            if (const auto found = self(self, child); found.first != nullptr) return found;
        }
        return {};
    };
    return find(find, tree.root);
}

// Reports where a copy or move constructor constructs an object of its own
// type from `that` whole, which calls that constructor again and recurses
// until the stack overflows: a local or statement parameter `copy`
// initialized from it, `x := that` or `x: T = (that)`, a capture `that$`, a
// constructor call `T(that)` or `:T = that`, or an argument, also `move that`,
// that each candidate takes `copy` as the type or a type the call deduces, `_`
// or a template parameter `U` of the function. A copy constructor
// copies `that`, and its object `this`, so; a move constructor moves `that`
// where it is moved, `move that` or its last use, and elsewhere copies it with
// the copy constructor. A function expression in the constructor constructs
// so through its captures. The functions generated from a constructor share
// its body, checked once.
auto check_recursive_construction(const ir_program& program, const scope_model& scopes,
                                  const known_callees& callees, const initialization_plan& plan,
                                  std::vector<diagnostic>& diagnostics) -> void {
    struct constructor final {
        const ir_declaration* function = nullptr;
        const scope_entry* type = nullptr;
        const scope_entry* that = nullptr;
        const scope_entry* self = nullptr;
        bool moves = false;
    };
    // Each constructor from `that`, by its `that`.
    auto constructors = std::unordered_map<const scope_entry*, constructor>{};
    auto lambdas = std::unordered_map<std::string_view, symbol_id>{};
    ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& function) {
        if (is_function_expression_name(function.name)) {
            lambdas.emplace(function.name, function.symbol);
        }
        const auto* that = that_parameter(function);
        if (function.is_generated || !has_receiver(function, passing_style::out) ||
            that == nullptr ||
            (that->passing != passing_style::in && that->passing != passing_style::move)) {
            return;
        }
        const auto* type = scopes.enclosing_type(scopes.inside(function.symbol));
        if (const auto* entry = scopes.declared_as(*that); entry != nullptr && type != nullptr) {
            constructors.emplace(entry, constructor{&function, type, entry,
                scopes.declared_as(function.parameters.front()),
                that->passing == passing_style::move});
        }
    });
    if (constructors.empty()) return;
    // The text of each capture, which holds its last uses.
    auto capture_keys = std::unordered_map<const parsed_expression*, text_key>{};
    for (const auto& expression : program.function_expressions) {
        const auto symbol = lambdas.find(expression.name);
        for (auto index = std::size_t{0};
             symbol != lambdas.end() && index < expression.captures.size(); ++index) {
            capture_keys.emplace(&expression.captures[index].expression,
                text_key{symbol->second, text_key::part::capture,
                         static_cast<std::uint32_t>(index)});
        }
    }
    const auto capture_message = [](std::string_view name, bool moves) {
        return "capturing '" + std::string{name} + "' " + (moves ? "moves" : "copies") +
            " it with this " + (moves ? "move" : "copy") + " constructor, which recurses; "
            "capture its members instead, as '" + std::string{name} + ".member$'";
    };
    const auto& types = callees.types();
    auto reported = std::set<std::pair<std::uint32_t, std::uint32_t>>{};
    // Checks `text`, keyed `key`, evaluated at `point`; it initializes an
    // object of type `declared` when that is not null.
    const auto check = [&](const constructor& from, const parsed_expression& text,
                           const text_key& key, scope_point point, source_span span,
                           const type_id* declared) {
        if (text.empty()) return;
        const auto& tree = text.tree();
        const auto of_type = [&](const type_id& type, scope_point at) {
            return type.is_wildcard() || types.declared_type({type, at}) == from.type;
        };
        // The value an object is initialized from: `x`, `(x)` or `move x`.
        const auto* initial = declared != nullptr ? whole_expression(tree) : nullptr;
        if (initial != nullptr && initial->kind == expression_kind::argument &&
            tree.tokens[initial->op].text == "move") {
            initial = &ungrouped(tree.tokens, initial->children.front());
        }
        const auto* uses = plan.that_last_uses_in(from.function->symbol);
        for_each_mention(tree, scopes, [&](const mention& value) {
            const auto* named = value.compile_time || value.function_name ? nullptr
                : types.name_at(*value.text, value.token, point);
            if (named == nullptr || (named != from.that && (from.moves || named != from.self))) {
                return;
            }
            const auto& name = value.name();
            const auto captured = value.capture != nullptr;
            auto constructs = captured ? captures_whole(*value.capture, name)
                : initial != nullptr && value.text == &tree && is_single_name(*initial) &&
                    initial->first == value.token && of_type(*declared, point);
            // The call `value` is a whole argument of, also as `move that`.
            const auto [call, argument] = value.call != nullptr || captured
                ? std::pair{value.call, value.argument}
                : moved_argument_of(*value.text, value.token);
            if (!constructs && call != nullptr && value.callee_of == nullptr && !value.spread) {
                const auto candidates = types.callees(*value.text, *call, point);
                // A template parameter `U` of a callee is deduced unless the
                // callee names template arguments, `f<T>()`.
                const auto* callee = call->kind == expression_kind::call ? &call->children[0]
                                                                         : nullptr;
                if (callee != nullptr && callee->kind == expression_kind::member) {
                    callee = &callee->children[1];
                }
                auto deduces = callee != nullptr;
                for (auto index = deduces ? callee->first : 0; deduces && index < callee->last;
                     ++index) {
                    deduces = value.text->tokens[index].text != "<";
                }
                const auto deduced = [&](const type_id& type, const scope_entry& parameter) {
                    if (!deduces || type.kind != type_kind::name || type.is_global ||
                        type.components.size() != 1 || type.components.front().has_arguments) {
                        return false;
                    }
                    const auto* found =
                        scopes.lookup(type.components.front().identifier, parameter.point());
                    return found != nullptr && found->scope == parameter.scope &&
                        found->kind == scope_model::entry_kind::template_parameter;
                };
                // `v = that` assigns `v`.
                constructs = (candidates.constructs && candidates.constructed == from.type &&
                              call->kind != expression_kind::assignment) ||
                    (!candidates.unseen_function && !candidates.cpp1_named &&
                     candidates.all_bind(argument, [&](const parameter& found) {
                         const auto* entry = scopes.declared_as(found);
                         return found.passing == passing_style::copy && entry != nullptr &&
                             (of_type(found.type, entry->point()) || deduced(found.type, *entry));
                     }));
            }
            if (!constructs) return;
            if (from.moves && value.role != mention_role::moved) {
                // A capture's last uses are those of its own text.
                const auto capture = captured ? capture_keys.find(value.capture)
                                              : capture_keys.end();
                if (captured && capture == capture_keys.end()) return;
                const auto text_uses = uses != nullptr
                    ? uses->find(captured ? capture->second : key) : last_use_map::const_iterator{};
                const auto path = captured ? std::vector<std::size_t>{value.token} : value.path;
                if (uses == nullptr || text_uses == uses->end() ||
                    std::ranges::none_of(text_uses->second, [&](const last_use& use) {
                        return use.name == name && use.path == path;
                    })) {
                    return;
                }
            }
            const auto at = mention_span(text, value, span);
            if (!reported.insert({at.begin.line, at.begin.column}).second) return;
            const auto* kind = from.moves ? "move" : "copy";
            diagnostics.push_back({"recursive-construction", diagnostic_severity::error, at,
                captured ? capture_message(name, from.moves)
                    : std::string{from.moves ? "moving" : "copying"} + " '" + name +
                        "' here calls this " + kind + " constructor, which recurses - use its "
                        "members instead, as '" + name + ".member'"});
        }, &program.function_expressions);
    };
    const auto check_statement = [&](const constructor& from, const statement& value) {
        const auto point = scopes.at(value);
        const auto key = [&](text_key::part which, std::size_t index = 0) {
            return statement_key(value, which, index);
        };
        switch (value.kind) {
        case statement_kind::declaration_statement: {
            const auto& form = value.as<statement::declaration_form>();
            if (form.declaration && form.declaration->kind == declaration_kind::object &&
                !form.declaration->is_alias) {
                check(from, form.declaration->initializer, key(text_key::part::initializer),
                      point, value.span, &form.declaration->type);
            }
            break;
        }
        case statement_kind::destructuring_statement:
            check(from, value.as<statement::destructuring_form>().initializer,
                  key(text_key::part::initializer), point, value.span, nullptr);
            break;
        case statement_kind::expression:
        case statement_kind::discard_statement:
        case statement_kind::return_statement:
            check(from, value.as<statement::expression_form>().text, key(text_key::part::text),
                  point, value.span, nullptr);
            break;
        case statement_kind::block:
        case statement_kind::unsafe_block: {
            const auto& form = value.as<statement::block_form>();
            for (auto index = std::size_t{0}; index < form.parameters.size(); ++index) {
                const auto& parameter = form.parameters[index];
                check(from, parameter.initializer, key(text_key::part::parameter, index),
                      scopes.at(parameter), value.span,
                      parameter.value.passing == passing_style::copy ? &parameter.value.type
                                                                     : nullptr);
            }
            break;
        }
        case statement_kind::if_statement:
            check(from, value.as<statement::if_form>().condition, key(text_key::part::condition),
                  point, value.span, nullptr);
            break;
        case statement_kind::while_statement:
        case statement_kind::do_statement:
        case statement_kind::for_statement: {
            const auto& form = value.as<statement::loop_form>();
            check(from, form.condition, key(text_key::part::condition), point, value.span,
                  nullptr);
            check(from, form.next, key(text_key::part::next), point, value.span, nullptr);
            break;
        }
        default:
            break;
        }
    };
    ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& function) {
        if (function.kind != declaration_kind::function || function.is_generated) return;
        // A function expression's `that` is that of the constructor it is in.
        const auto* that = scopes.lookup("that", scopes.inside(function.symbol));
        const auto found = constructors.find(that);
        if (that == nullptr || found == constructors.end()) return;
        const auto& from = found->second;
        // A postcondition's capture is taken on entry, a copy.
        for (const auto& contract : function.contracts) {
            for (const auto& capture : contract.captures) {
                const auto at = token_span(capture.expression, 0, function.span);
                for (const auto* name : {"that", "this"}) {
                    if (!from.moves && captures_whole(capture.expression, name) &&
                        reported.insert({at.begin.line, at.begin.column}).second) {
                        diagnostics.push_back({"recursive-construction",
                            diagnostic_severity::error, at, capture_message(name, false)});
                    }
                }
            }
        }
        if (function.function_statements) {
            ir_detail::visit_statements(function.function_statements->statements,
                [&](const statement& value) { check_statement(from, value); });
        }
    });
}

}  // namespace

}  // namespace cppfront_nextgen::safety_detail

namespace cppfront_nextgen {

using namespace safety_detail;

auto initialization_plan::constructions_in(statement_id value) const
    -> const std::vector<construction>* {
    const auto found = constructions.find(value);
    return found == constructions.end() ? nullptr : &found->second;
}

auto initialization_plan::last_uses_in(const text_key& text) const
    -> const std::vector<last_use>* {
    const auto found = last_uses.find(text);
    return found == last_uses.end() ? nullptr : &found->second;
}

auto initialization_plan::that_last_uses_in(symbol_id function) const -> const last_use_map* {
    const auto found = that_last_uses.find(function);
    return found == that_last_uses.end() ? nullptr : &found->second;
}

auto analyze_safety(const ir_program& program, bool check_comparisons,
                    const experiment_set& experiments) -> safety_result {
    return analyze_safety(program, scope_model{program}, check_comparisons, experiments);
}

auto analyze_safety(const ir_program& program, const scope_model& scopes,
                    bool check_comparisons, const experiment_set& experiments,
                    const name_table* names) -> safety_result {
    auto output = safety_result{};
    auto& diagnostics = output.diagnostics;
    const auto use_after_move = experiments.enabled("use-after-move");
    // The `@linear` types, whose values the flow analysis follows (experiment `linear`).
    auto linear_types = std::set<symbol_id>{};
    ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& declaration) {
        if (experiments.enabled("linear") && declaration.kind == declaration_kind::type &&
            std::find(declaration.metaclasses.begin(), declaration.metaclasses.end(),
                      "linear") != declaration.metaclasses.end()) {
            linear_types.insert(declaration.symbol);
        }
    });
    // The definite last uses come first: the translator moves a linear value there.
    const auto types = known_types{program, scopes, names};
    const auto callees = known_callees{types};
    find_last_uses_with_holders(program, scopes, callees, experiments, output.plan, diagnostics);
    output.plan.unchanged_captures = unchanged_capture_lambdas(program, types);
    find_out_arguments(program, callees, output.plan);
    // A generated member may share its source member's body, which is analyzed once.
    auto analyzed = std::set<const function_body*>{};
    check_own_initializers(program, scopes, diagnostics);
    check_capture_scopes(program, scopes, types, diagnostics);
    if (names != nullptr) check_uncaptured_names(program, scopes, *names, diagnostics);
    check_constant_captures(program, diagnostics);
    check_template_signature_lambdas(program, scopes, diagnostics);
    check_deferred_references(program, scopes, diagnostics);
    check_deduced_lists(program, diagnostics);
    check_member_reads(program, scopes, diagnostics);
    check_namespace_object_reads(program, scopes, diagnostics);
    check_namespace_names(program, scopes, diagnostics);
    ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& declaration) {
        if (auto message = comparison_return_error(declaration, scopes); !message.empty()) {
            diagnostics.push_back({"comparison-return-type", diagnostic_severity::error,
                                   declaration.span, std::move(message)});
        }
        if (declaration.kind == declaration_kind::object &&
            declaration.scope == declaration_scope::namespace_scope &&
            declaration.alias.empty() && declaration.body.empty()) {
            diagnostics.push_back({
                "uninitialized-namespace-object", diagnostic_severity::error,
                declaration.span, "namespace-scope object must have an initializer"});
        }
        const auto expression_body = declaration.kind == declaration_kind::function &&
            !declaration.function_statements && !declaration.body.empty() &&
            !declaration.is_generated;
        // An expression body returns `-> forward _` by default (functions.md).
        const auto reference = !declaration.is_generated &&
            (declaration.deduction == return_deduction::by_forwarding_ref ||
             declaration.deduction == return_deduction::by_forwarding_typed);
        const auto forwards = reference || (!declaration.is_generated &&
            (declaration.deduction == return_deduction::by_forwarding ||
             (expression_body && return_form_of(declaration) == return_form::implicit_deduced)));
        // A discard `_ = value` returns nothing.
        const auto discards = expression_body &&
            expression_body_text(declaration.body).source() != declaration.body.source();
        if (!reference && !declaration.is_generated && deduces_result_type(declaration)) {
            if (expression_body && !discards && is_returned_list(declaration.body)) {
                diagnostics.push_back({"deduced-return-list", diagnostic_severity::error,
                    token_span(declaration.body, 0, declaration.span),
                    std::string{deduced_list_message}});
            }
            else if (!expression_body && declaration.function_statements) {
                check_deduced_list_returns(declaration.function_statements->statements,
                                           diagnostics);
            }
        }
        if (reference && expression_body && is_returned_list(declaration.body)) {
            diagnostics.push_back({"forward-return-reference", diagnostic_severity::error,
                token_span(declaration.body, 0, declaration.span),
                std::string{forward_temporary_message}});
        }
        else if (forwards && expression_body && !discards &&
                 returns_into_function(declaration.body, declaration, program, scopes, {},
                                       reference, {{}, {}, &types})) {
            if (reference) {
                diagnostics.push_back({"forward-return-reference", diagnostic_severity::error,
                    token_span(declaration.body, 0, declaration.span),
                    std::string{forward_return_message}});
            }
            else {
                output.plan.value_returns.insert({declaration.symbol, text_key::part::body});
            }
        }
        if (const auto message = expression_body && !discards
                ? owned_return_message(declaration.body, declaration, scopes, {}, {{}, {}, &types})
                : std::string_view{};
            !message.empty()) {
            diagnostics.push_back({"owned-address-return", diagnostic_severity::error,
                token_span(declaration.body, 0, declaration.span), std::string{message}});
        }
        if (expression_body && !discards) {
            const auto body = expression_body_text(declaration.body);
            const auto* whole = whole_expression(body.tree());
            if (whole != nullptr &&
                captures_into_function(body.tree(), *whole, declaration,
                                       program.function_expressions, scopes, {},
                                       {{}, {}, &types})) {
                diagnostics.push_back({"dangling-capture", diagnostic_severity::error,
                    token_span(declaration.body, 0, declaration.span),
                    std::string{dangling_capture_message}});
            }
        }
        if (!expression_body && (!declaration.function_statements ||
                                 !analyzed.insert(declaration.function_statements.get()).second)) {
            return;
        }
        if (!expression_body) {
            auto referents = parameter_referents{{}, {}, &types};
            add_parameter_referents(declaration.function_statements->statements, scopes,
                                    referents);
            if (forwards) {
                check_forward_returns(declaration.function_statements->statements, declaration,
                                      program, scopes, referents, reference, output.plan,
                                      diagnostics);
            }
            check_returns(declaration.function_statements->statements, declaration, scopes,
                          referents, diagnostics);
            check_escaping_captures(declaration.function_statements->statements, declaration,
                                    program, scopes, referents, diagnostics);
        }

        auto analyses = flow_analyses{output.plan, scopes, program.function_expressions, callees,
                                      use_after_move, experiments.enabled("try-operator"),
                                      linear_types};
        auto walk = flow_analyses::walk{analyses, scopes};
        auto context = flow_context{&diagnostics};
        auto state = flow_analyses::path{};
        for (const auto& parameter : declaration.parameters) {
            // The body initializes an `out` parameter, which `_` cannot name.
            if (parameter.passing == passing_style::out && parameter.name == "_") {
                diagnostics.push_back({"unnamed-out-parameter", diagnostic_severity::error,
                    parameter.name_span, "an 'out' parameter must be named, since the "
                    "function must initialize it"});
            }
            const auto* entry = scopes.declared_as(parameter);
            if (entry != nullptr && !is_this_parameter(parameter) && parameter.name != "_") {
                analyses.declare(state.facts, *entry, 0);
            }
        }
        if (const auto* expression = find_function_expression(program.function_expressions,
                                                              declaration.name)) {
            for (const auto& capture : expression->captures) {
                if (const auto* entry = scopes.declared_as(capture)) {
                    analyses.declare(state.facts, *entry, 0);
                }
            }
        }
        analyses.check_entry_contracts(declaration, state, context);
        auto data = function_flow_data{analyses.postcondition_reads(declaration, state.facts,
                                                                    context)};
        for (const auto& initializer : declaration.member_initializers) {
            if (initializer.source) data.member_initializations.insert(*initializer.source);
        }
        data.forwards = reference;
        context.function = &data;
        if (expression_body) analyses.analyze_expression_body(walk, declaration, state, context);
        else {
            // The closing brace of the body.
            auto brace = declaration.span.end;
            if (brace.column > 1) --brace.column;
            walk.analyze_body(declaration.function_statements->statements, state, context,
                              source_span{brace, brace}, returns_value(declaration));
        }
        flow::definite_init::report_uninitialized(state.facts.init, !state.leaves, diagnostics);
    });
    safety_detail::check_comparisons(program, types, check_comparisons, experiments, diagnostics);
    check_marked_arguments(program, types, diagnostics);
    check_temporary_lifetimes(program, types, diagnostics);
    check_recursive_construction(program, scopes, callees, output.plan, diagnostics);
    auto copies = member_copy_checker{scopes, output.plan, diagnostics};
    ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& declaration) {
        copies.check(declaration);
    });
    return output;
}

}  // namespace cppfront_nextgen
