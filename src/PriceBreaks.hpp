// The price of a part at a quantity, from its record's quantity price tiers (owner 2026-12-07,
// PEAS distributorInfo.priceBreaks[] {quantity, unitPrice, currency}).
//
// Rule: the price at a requested quantity is the tier with the LARGEST quantity <= the one
// asked (a tier's upper bound is the next tier's quantity, as the schema states). Each outcome
// is typed (PriceAtQuantity):
//   * TierFound          a tier applies;
//   * BelowMinimumTier   the quantity asked is below the list's first tier: there is NO price
//                        at it on record (the first tier's price is never used in its place);
//   * AmbiguousTier      two tiers state the quantity that applies, at different prices or
//                        currencies: which one is meant is not on record;
//   * NoPriceBreaks      the record states no tiers;
//   * NoQuantityAsked    the request named no quantity (options.priceQuantity);
//   * MixedCurrencies    (the part's headline only) its distributors' tiers that apply are in
//                        different currencies, so no one price is the lowest.
// The part's headline price at the quantity is the lowest of its distributors' applying tiers
// (all in one currency), with that distributor named; each distributor's own outcome is listed.
// `cost` (one unit cost per distributor, no quantity) stays a separate quote and is never read
// as a tier.
#pragma once
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace kelvin {

enum class PriceAtQuantity {
    NoQuantityAsked,
    NoPriceBreaks,
    TierFound,
    BelowMinimumTier,
    AmbiguousTier,
    MixedCurrencies,
};

inline const char* to_string(PriceAtQuantity p) {
    switch (p) {
        case PriceAtQuantity::NoQuantityAsked: return "noQuantityAsked";
        case PriceAtQuantity::NoPriceBreaks: return "noPriceBreaks";
        case PriceAtQuantity::TierFound: return "tierFound";
        case PriceAtQuantity::BelowMinimumTier: return "belowMinimumTier";
        case PriceAtQuantity::AmbiguousTier: return "ambiguousTier";
        case PriceAtQuantity::MixedCurrencies: return "mixedCurrencies";
    }
    return "?";
}

struct PriceTier {
    double quantity = 0;
    double unit_price = 0;
    std::string currency;
};

struct TierPick {
    PriceAtQuantity outcome = PriceAtQuantity::NoPriceBreaks;
    std::optional<PriceTier> tier;  // set for TierFound only
};

// The tier that applies at `quantity` in one distributor's list (any order).
inline TierPick tier_at(const std::vector<PriceTier>& tiers, double quantity) {
    TierPick out;
    if (tiers.empty()) return out;
    const PriceTier* best = nullptr;
    bool ambiguous = false;
    for (const PriceTier& t : tiers) {
        if (t.quantity > quantity) continue;
        if (!best || t.quantity > best->quantity) {
            best = &t;
            ambiguous = false;
        } else if (t.quantity == best->quantity &&
                   (t.unit_price != best->unit_price || t.currency != best->currency)) {
            ambiguous = true;
        }
    }
    if (!best) {
        out.outcome = PriceAtQuantity::BelowMinimumTier;
        return out;
    }
    if (ambiguous) {
        out.outcome = PriceAtQuantity::AmbiguousTier;
        return out;
    }
    out.outcome = PriceAtQuantity::TierFound;
    out.tier = *best;
    return out;
}

// One distributor's tiers as the row stores them (Views.cpp read_distributor_prices).
inline std::vector<PriceTier> tiers_of(const nlohmann::json& entry) {
    std::vector<PriceTier> v;
    for (const auto& t : entry.at("tiers"))
        v.push_back({t.at("quantity").get<double>(), t.at("unitPrice").get<double>(),
                     t.at("currency").get<std::string>()});
    return v;
}

struct PartPrice {
    PriceAtQuantity outcome = PriceAtQuantity::NoQuantityAsked;
    std::optional<PriceTier> tier;  // the headline tier (TierFound)
    std::string distributor;        // whose tier it is
};

// The headline price at `quantity` over every distributor's tiers (row price_breaks JSON).
inline PartPrice part_price_at(const std::string& price_breaks, std::optional<double> quantity,
                               nlohmann::json* per_distributor = nullptr) {
    PartPrice out;
    const nlohmann::json breaks =
        price_breaks.empty() ? nlohmann::json::array() : nlohmann::json::parse(price_breaks);
    bool ambiguous = false, mixed = false;
    for (const auto& e : breaks) {
        nlohmann::json d = e;
        if (quantity) {
            const TierPick p = tier_at(tiers_of(e), *quantity);
            d["atQuantity"] = {{"outcome", to_string(p.outcome)}};
            if (p.tier) {
                d["atQuantity"]["unitPrice"] = p.tier->unit_price;
                d["atQuantity"]["currency"] = p.tier->currency;
                d["atQuantity"]["tierQuantity"] = p.tier->quantity;
                if (!out.tier) {
                    out.tier = p.tier;
                    out.distributor = e.value("distributor", "");
                } else if (out.tier->currency != p.tier->currency) {
                    mixed = true;
                } else if (p.tier->unit_price < out.tier->unit_price) {
                    out.tier = p.tier;
                    out.distributor = e.value("distributor", "");
                }
            }
            ambiguous = ambiguous || p.outcome == PriceAtQuantity::AmbiguousTier;
        }
        if (per_distributor) per_distributor->push_back(std::move(d));
    }
    if (!quantity) {
        out.outcome = PriceAtQuantity::NoQuantityAsked;
        out.tier.reset();
        out.distributor.clear();
    } else if (breaks.empty()) {
        out.outcome = PriceAtQuantity::NoPriceBreaks;
    } else if (mixed) {
        out.outcome = PriceAtQuantity::MixedCurrencies;
        out.tier.reset();
        out.distributor.clear();
    } else if (out.tier) {
        out.outcome = PriceAtQuantity::TierFound;
    } else if (ambiguous) {
        out.outcome = PriceAtQuantity::AmbiguousTier;
    } else {
        out.outcome = PriceAtQuantity::BelowMinimumTier;
    }
    return out;
}

// A candidate's `price` block (every selector: MOSFET, diode, capacitor, magnetic):
//   quantity            the quantity asked (null = none);
//   atQuantity          the headline unit price there (null unless atQuantityOutcome is
//                       tierFound), with currency / atQuantityDistributor / atQuantityTier;
//   atQuantityOutcome   PriceAtQuantity, as its string;
//   quotes              the distributors' unit costs (cost, no quantity), as before;
//   breaks              each distributor's tiers and, when a quantity is asked, its own outcome;
//   basis               the headline's basis in words.
inline nlohmann::json price_json(const std::string& price_quotes, const std::string& price_breaks,
                                 std::optional<double> quantity) {
    using nlohmann::json;
    json p;
    p["quantity"] = quantity ? json(*quantity) : json(nullptr);
    json per = json::array();
    const PartPrice pp = part_price_at(price_breaks, quantity, &per);
    p["atQuantityOutcome"] = to_string(pp.outcome);
    p["atQuantity"] = nullptr;
    if (pp.tier) {
        p["atQuantity"] = pp.tier->unit_price;
        p["currency"] = pp.tier->currency;
        p["atQuantityDistributor"] = pp.distributor;
        p["atQuantityTier"] = pp.tier->quantity;
    }
    p["quotes"] = price_quotes.empty() ? json::array() : json::parse(price_quotes);
    p["breaks"] = std::move(per);
    char b[160];
    const bool has_quotes = !price_quotes.empty();
    const std::string unit_costs =
        has_quotes ? "; the unit costs in quotes state no quantity and are not read as a tier" : "";
    switch (pp.outcome) {
        case PriceAtQuantity::TierFound:
            std::snprintf(b, sizeof b, "the lowest distributor price tier at %g pieces: the %g-piece tier",
                          *quantity, pp.tier->quantity);
            p["basis"] = std::string(b) + " of " +
                         (pp.distributor.empty() ? std::string("an unnamed distributor") : pp.distributor) +
                         " (the tier with the largest quantity not above the one asked)";
            break;
        case PriceAtQuantity::BelowMinimumTier:
            std::snprintf(b, sizeof b, "not stated at %g pieces: below every distributor's first price tier",
                          *quantity);
            p["basis"] = std::string(b) + " (the first tier's price is not used below it)" + unit_costs;
            break;
        case PriceAtQuantity::AmbiguousTier:
            std::snprintf(b, sizeof b, "not stated at %g pieces: a distributor states two prices for the "
                          "tier that applies", *quantity);
            p["basis"] = std::string(b) + unit_costs;
            break;
        case PriceAtQuantity::MixedCurrencies:
            std::snprintf(b, sizeof b, "not stated as one price at %g pieces: the distributors' tiers "
                          "that apply are in different currencies (each is listed in breaks)", *quantity);
            p["basis"] = b;
            break;
        case PriceAtQuantity::NoPriceBreaks:
            p["basis"] = has_quotes ? "unit cost as the distributor states it; the record carries no "
                                      "price breaks, so the price at a given quantity is not stated"
                                    : "not stated: the record carries no distributor cost";
            break;
        case PriceAtQuantity::NoQuantityAsked:
            p["basis"] = !price_breaks.empty()
                             ? std::string("no quantity asked (priceQuantity): the price tiers are "
                                           "listed in breaks") +
                                   (has_quotes ? "; the unit costs in quotes state no quantity" : "")
                         : has_quotes ? "unit cost as the distributor states it; the record carries "
                                        "no price breaks, so the price at a given quantity is not stated"
                                      : "not stated: the record carries no distributor cost";
            break;
    }
    return p;
}

}  // namespace kelvin
