#include "pch.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "components/base/Component.h"
#include "data/BombData.h"
#include "data/IconStorage.h"
#include "data/PlayerData.h"
#include "resources/CommonResources.h"
#include "text/NormalTextRenderer.h"

#include "components/content/MinimapComponent.h"

using namespace std::string_view_literals;

namespace CsgoHud {

// == MinimapComponent ==

MinimapComponent::MinimapComponent(CommonResources &commonResources):
	Component(commonResources),
	droppedBombColor{commonResources.configuration.colors.tPrimary},
	plantedBombColor{1, 0, 0, 1},
	defusedBombColor{0, 1, 0, 1},
	ctColor{commonResources.configuration.colors.ctPrimary},
	tColor{commonResources.configuration.colors.tPrimary},
	neutralColor{0.8f, 0.8f, 0.8f, 1},
	ctSmokeColor{commonResources.configuration.colors.ctSmoke},
	tSmokeColor{commonResources.configuration.colors.tSmoke},
	neutralSmokeColor{0.8f, 0.8f, 0.8f, 0.7f},
	bombRedFlashColor{1, 0.6f, 0.6f, 1},
	bombWhiteFlashColor{1, 1, 1, 1},
	explosionInnerAnimation{{{{0, 0}, {0, 0.25f}, {0.25f, 1}, {4000, 1}}}},
	explosionOuterAnimation{{{{0, 0}, {0, 1}, {0.1f, 0.9f}, {4000, 1}}}}
{
	float currentFlashTime = 40000;
	while (currentFlashTime > 1000) {
		flashTimes.push_back(static_cast<int>(currentFlashTime));
		currentFlashTime -= std::max(150.f, 100.f + 900.f * currentFlashTime / 40000);
	}

	auto &renderTarget = *commonResources.renderTarget;
	const auto &colors = commonResources.configuration.colors;
	renderTarget.CreateSolidColorBrush({1, 1, 1, 1}, whiteBrush.put());
	renderTarget.CreateSolidColorBrush(colors.ctPrimary, ctBrush.put());
	renderTarget.CreateSolidColorBrush(colors.tPrimary, tBrush.put());
	renderTarget.CreateSolidColorBrush({0.94f, 0.79f, 0.25f, 0.7f}, bombsiteNameBrush.put());
	renderTarget.CreateSolidColorBrush({1, 0, 0, 1}, bombBrush.put());
	renderTarget.CreateSolidColorBrush({1, 1, 1, 1}, flashBrush.put());
	renderTarget.CreateSolidColorBrush({0.8f, 0.8f, 0.8f, 1}, smokeBrush.put());
	renderTarget.CreateSolidColorBrush({1, 0.5f, 0.5f, 1}, fireBrush.put());

	auto &writeFactory = *commonResources.writeFactory;
	winrt::com_ptr<IDWriteTextFormat> textFormat;
	const auto fontFamily = commonResources.configuration.fontFamily.c_str();
	const float
		fontOffsetRatio = commonResources.configuration.fontOffsetRatio,
		fontLineHeightRatio = commonResources.configuration.fontLineHeightRatio;
	writeFactory.CreateTextFormat(
		fontFamily, nullptr,
		DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
		12, L"", textFormat.put()
	);
	textFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
	numberRenderer.emplace(commonResources, textFormat, fontOffsetRatio, fontLineHeightRatio);
	textFormat = nullptr;
	writeFactory.CreateTextFormat(
		fontFamily, nullptr,
		DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
		16, L"", textFormat.put()
	);
	textFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
	bombsiteNameRenderer.emplace(commonResources, textFormat, fontOffsetRatio, fontLineHeightRatio);

	renderTarget.CreateLayer(layer1.put());
	renderTarget.CreateLayer(layer2.put());

	commonResources.eventBus.listenToTimeEvent([this](const int timePassed) { advanceTime(timePassed); });
}

void MinimapComponent::advanceTime(const int timePassed) {
	auto trailsEnd = trails.end();
	for (auto iterator = trails.begin(); iterator != trailsEnd;) {
		auto &trail = iterator->second;
		trail.timeLeft -= timePassed;
		if (trail.timeLeft <= 0) iterator = trails.erase(iterator);
		else ++iterator;
	}

	currentGrenadePositionMap.clear();
	const auto &grenades = commonResources.grenades;
	const auto processGrenade = [this](const unsigned long id, const GrenadesData::Grenade &grenade) {
		const auto previousPositionIterator = previousGrenadePositionMap.find(id);
		if (previousPositionIterator != previousGrenadePositionMap.end() && (
			previousPositionIterator->second.x != grenade.position.x
			|| previousPositionIterator->second.y != grenade.position.y
			|| previousPositionIterator->second.z != grenade.position.z
		)) {
			const auto iterator = trails.find(id);
			if (iterator == trails.end()) {
				trails.emplace(id, Trail{
					{previousPositionIterator->second, grenade.position},
					grenade.throwerFound
						? grenade.throwerTeam ? ctColor : tColor
						: neutralColor,
					3000, 8000,
					grenade.throwerFound
				});
			} else {
				auto &trail = iterator->second;
				trail.points.push_back(grenade.position);
				if (!trail.resolved && grenade.throwerFound) {
					trail.color = grenade.throwerTeam ? ctColor : tColor;
					trail.resolved = true;
				}
				trail.timeLeft = 8000;
			}
		}
		currentGrenadePositionMap.emplace(id, grenade.position);
	};
	for (const auto &entry : grenades.fragGrenades) processGrenade(entry.first, entry.second);
	for (const auto &entry : grenades.stunGrenades) processGrenade(entry.first, entry.second);
	for (const auto &entry : grenades.smokeGrenades) processGrenade(entry.first, entry.second);
	for (const auto &entry : grenades.incendiaryGrenades) processGrenade(entry.first, entry.second);
	for (const auto &entry : grenades.decoyGrenades) processGrenade(entry.first, entry.second);
	std::swap(previousGrenadePositionMap, currentGrenadePositionMap);
}

void MinimapComponent::paint(const D2D1::Matrix3x2F &transform, const D2D1_SIZE_F &parentSize) {
	const auto &map = commonResources.map;

	if (!map.mapAvailable) return;

	auto &renderTarget = *commonResources.renderTarget;
	renderTarget.SetTransform(transform);

	// Draw the map image.
	const float
		imageScale = parentSize.width / map.mapWidth,
		effectiveScale = map.mapScale / imageScale;
	renderTarget.DrawBitmap(
		map.mapImage.get(), {0, 0, parentSize.width, map.mapHeight * imageScale}, 1,
		D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR, nullptr, nullptr
	);

	const float
		lowerLevelOffsetX = map.hasLowerLevel ? map.lowerLevelOffsetX * imageScale : 0,
		lowerLevelOffsetY = map.hasLowerLevel ? map.lowerLevelOffsetY * imageScale : 0;

	// Draw bombsite names.
	auto drawBombsiteName = [
		this, &renderTarget, &map, imageScale, effectiveScale, lowerLevelOffsetX, lowerLevelOffsetY
	](std::wstring_view name, const D2D1_VECTOR_3F &position) {
		float
			x = (position.x - map.leftCoordinate) / effectiveScale,
			y = (map.topCoordinate - position.y) / effectiveScale,
			z = position.z;
		if (map.hasLowerLevel && z < map.levelSeparationHeight) {
			x += lowerLevelOffsetX;
			y += lowerLevelOffsetY;
		}
		bombsiteNameRenderer->draw(name, {x - 10, y - 10, x + 10, y + 10}, bombsiteNameBrush);
	};
	drawBombsiteName(L"A"sv, map.bombsiteACenter);
	drawBombsiteName(L"B"sv, map.bombsiteBCenter);

	// Draw the players and the bomb.
	winrt::com_ptr<ID2D1SpriteBatch> spriteBatch;
	renderTarget.CreateSpriteBatch(spriteBatch.put());
	auto drawIcon = [this, &spriteBatch](
		const int index, const float x, const float y, const float halfSize, const D2D1_COLOR_F &color
	) {
		const auto &icon = commonResources.icons[index];
		const float halfWidth = halfSize * icon.width / icon.height;
		const D2D1_RECT_F destinationRect
			= {x - halfWidth, y - halfSize, x + halfWidth, y + halfSize};
		spriteBatch->AddSprites(1, &destinationRect, &icon.bounds, &color, nullptr, 0, 0, 0, 0);
	};
	auto commitIconDraws = [this, &renderTarget, &spriteBatch] {
		const auto oldMode = renderTarget.GetAntialiasMode();
		renderTarget.SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
		renderTarget.DrawSpriteBatch(
			spriteBatch.get(), commonResources.icons.getBitmap(),
			D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
			D2D1_SPRITE_OPTIONS_NONE
		);
		renderTarget.SetAntialiasMode(oldMode);
	};
	auto drawPlayerMarkerComponent = [this, &renderTarget](
		const float x, const float y, const std::optional<float> angleIn, const float additionalSize,
		const winrt::com_ptr<ID2D1SolidColorBrush> &brush
	) {
		const float radius = 8.f + additionalSize;
		renderTarget.FillEllipse({x, y, radius, radius}, brush.get());
		if (angleIn) {
			const float angle = *angleIn;
			winrt::com_ptr<ID2D1PathGeometry> path;
			commonResources.d2dFactory->CreatePathGeometry(path.put());
			winrt::com_ptr<ID2D1GeometrySink> sink;
			path->Open(sink.put());
			auto computePoint = [x, y](const float radius, const float angle) {
				// Gotta flip the Y offset as the screen XY is different from the game XY.
				return D2D1_POINT_2F{x + radius * std::cos(angle), y - radius * std::sin(angle)};
			};
			sink->BeginFigure(
				computePoint(radius, angle + std::numbers::pi_v<float>/4), // Left.
				D2D1_FIGURE_BEGIN_FILLED
			);
			sink->AddLine(computePoint(radius * std::numbers::sqrt2_v<float>, angle)); // Center.
			sink->AddLine(computePoint(radius, angle - std::numbers::pi_v<float>/4)); // Right.
			sink->EndFigure(D2D1_FIGURE_END_CLOSED);
			sink->Close();
			renderTarget.FillGeometry(path.get(), brush.get());
		}
	};
	auto drawPlayerEffect = [this, &renderTarget, &drawPlayerMarkerComponent](
		const float x, const float y, const std::optional<float> angle, const int amount, const float multiplier,
		const D2D1_RECT_F &bounds, const winrt::com_ptr<ID2D1SolidColorBrush> &brush
	) {
		if (amount == 0) return;
		renderTarget.PushLayer(
			{
				bounds,
				nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(),
				amount * multiplier / 255.f, nullptr,
				D2D1_LAYER_OPTIONS_NONE
			},
			layer2.get()
		);
		drawPlayerMarkerComponent(x, y, angle, 0.f, brush);
		renderTarget.PopLayer();
	};
	auto drawPlayerMarker = [
		this, &transform, &renderTarget, &drawIcon, &drawPlayerMarkerComponent, &drawPlayerEffect
	](
		const PlayerData &player,
		const float x, const float y, const std::optional<float> angle,
		const float outlineSize, const float alpha, const int slot,
		const winrt::com_ptr<ID2D1SolidColorBrush> &brush, const float deathAlpha, const D2D1_COLOR_F &deathColor
	) {
		static const float LAYER_RANGE = 32;
		const D2D1_RECT_F bounds = {x - LAYER_RANGE, y - LAYER_RANGE, x + LAYER_RANGE, y + LAYER_RANGE};
		if (alpha != 1) renderTarget.PushLayer(
			{
				bounds,
				nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(),
				alpha, nullptr,
				D2D1_LAYER_OPTIONS_NONE
			},
			layer1.get()
		);
		if (deathAlpha < 0) {
			drawPlayerMarkerComponent(x, y, angle, outlineSize, whiteBrush);
			drawPlayerMarkerComponent(x, y, angle, 0.f, brush);
			drawPlayerEffect(x, y, angle, player.flashAmount, 0.6f, bounds, flashBrush);
			drawPlayerEffect(x, y, angle, player.smokeAmount, 0.6f, bounds, smokeBrush);
			drawPlayerEffect(x, y, angle, player.fireAmount, 0.6f, bounds, fireBrush);
			numberRenderer->draw(
				std::to_wstring(
					commonResources.configuration.formatting.showTenthPlayerAsZero && slot == 9 ? 0 : slot + 1
				),
				bounds, whiteBrush
			);
		} else {
			D2D1_COLOR_F color = {
				deathColor.r, deathColor.g, deathColor.b, deathColor.a * deathAlpha
			};
			drawIcon(IconStorage::INDEX_X, x, y, 6, color);
		}
		if (alpha != 1) renderTarget.PopLayer();
	};
	auto drawPlayerMarkerSet = [
		this, &map, &renderTarget, effectiveScale, &drawPlayerMarker, lowerLevelOffsetX, lowerLevelOffsetY
	](const int slot, const float outlineSize) {
		const auto &player = *commonResources.players[slot];
		const float
			x = (player.position.x - map.leftCoordinate) / effectiveScale,
			y = (map.topCoordinate - player.position.y) / effectiveScale,
			z = player.position.z;
		const std::optional<float> angle = player.forward.x == 0 && player.forward.y == 0
				? std::nullopt
				: std::optional<float>(std::atan2(player.forward.y, player.forward.x));
		const auto &brush = player.team
			? ctBrush
			: player.hasC4OrDefuseKit ? bombBrush : tBrush;
		const auto &deathColor = player.team ? ctColor : tColor;
		float deathAlpha = -1;
		if (player.health == 0) {
			const int timePassed = commonResources.time - player.lastDeathTime;
			deathAlpha
				= timePassed < 3000 ? 1.f
				: timePassed < 5000 ? (5000 - timePassed) * 0.5f / 2000.f + 0.5f
				: 0.5f;
		}
		if (map.hasLowerLevel) {
			if (z >= map.levelSeparationTop) {
				drawPlayerMarker(player, x, y, angle, outlineSize, 1, slot, brush, deathAlpha, deathColor);
			} else if (z > map.levelSeparationBottom) {
				const float topAlpha = (z - map.levelSeparationBottom) / map.levelTransitionRange;
				drawPlayerMarker(
					player, x, y, angle, outlineSize,
					std::clamp(topAlpha / 0.5f, 0.f, 1.f),
					slot, brush, deathAlpha, deathColor
				);
				drawPlayerMarker(
					player, x + lowerLevelOffsetX, y + lowerLevelOffsetY, angle, outlineSize,
					std::clamp((1.f - topAlpha) / 0.5f, 0.f, 1.f),
					slot, brush, deathAlpha, deathColor
				);
			} else {
				drawPlayerMarker(
					player, x + lowerLevelOffsetX, y + lowerLevelOffsetY,
					angle, outlineSize, 1, slot, brush, deathAlpha, deathColor
				);
			}
		} else {
			drawPlayerMarker(player, x, y, angle, outlineSize, 1, slot, brush, deathAlpha, deathColor);
		}
	};
	const auto &players = commonResources.players;
	int activePlayerIndex = players.getActivePlayerIndex();
	if (activePlayerIndex != -1) {
		const auto &activePlayer = players[activePlayerIndex];
		if (!activePlayer || activePlayer->health == 0) activePlayerIndex = -1;
	}
	int bombCarrierIndex = -1;
	// Draw dead players first.
	for (int i = 0; i != 10; ++i) {
		const auto &player = players[i];
		if (player && player->health == 0) drawPlayerMarkerSet(i, 0.f);
	}

	// Draw underlaying grenade effects.
	auto drawGrenadeEffect = [this, &renderTarget](
		const float x, const float y, D2D1_COLOR_F color, const float alpha, const float radius
	) {
		color.a *= alpha;
		winrt::com_ptr<ID2D1SolidColorBrush> brush;
		renderTarget.CreateSolidColorBrush(color, brush.put());
		renderTarget.FillEllipse({{x, y}, radius, radius}, brush.get());
	};
	auto drawGrenadeEffects = [&map, effectiveScale, lowerLevelOffsetX, lowerLevelOffsetY, &drawGrenadeEffect](
		const D2D1_VECTOR_3F &position, const D2D1_COLOR_F &color, const float alpha, const float radius
	) {
		if (alpha <= 0) return;
		const float
			x = (position.x - map.leftCoordinate) / effectiveScale,
			y = (map.topCoordinate - position.y) / effectiveScale,
			z = position.z;
		if (map.hasLowerLevel) {
			if (z >= map.levelSeparationTop) {
				drawGrenadeEffect(x, y, color, alpha, radius);
			} else if (z > map.levelSeparationBottom) {
				const float alphaMultiplier = (z - map.levelSeparationBottom) / map.levelTransitionRange;
				drawGrenadeEffect(x, y, color, alpha * alphaMultiplier, radius);
				drawGrenadeEffect(
					x + lowerLevelOffsetX, y + lowerLevelOffsetY, color, alpha * (1-alphaMultiplier), radius
				);
			} else {
				drawGrenadeEffect(x + lowerLevelOffsetX, y + lowerLevelOffsetY, color, alpha, radius);
			}
		} else {
			drawGrenadeEffect(x, y, color, alpha, radius);
		}
	};
	const auto &grenades = commonResources.grenades;
	for (const auto &entry : grenades.burningAreas) {
		const auto &area = entry.second;
		if (area.extinguished && area.burningTime >= 500) continue;
		float alpha = std::min(500, area.burningTime) / 500.f;
		if (area.extinguished) alpha = 1 - alpha;
		for (const auto &subentry : area.pieceMap) {
			const auto &piece = subentry.second;
			const auto position = piece.position;
			drawGrenadeEffects(
				{position.x, position.y, position.z}, {1, 0.6f, 0.35f, 0.3f},
				std::min(alpha, std::min(500, piece.burningTime) / 500.f),
				80 / effectiveScale
			);
		}
	}

	const auto &bomb = commonResources.bomb;
	if (
		bomb.bombState != BombData::State::CARRIED
		&& bomb.bombState != BombData::State::PLANTING
		&& bomb.bombState != BombData::State::EXPLODED
	) {
		const float
			x = (bomb.bombPosition.x - map.leftCoordinate) / effectiveScale,
			y = (map.topCoordinate - bomb.bombPosition.y) / effectiveScale,
			z = bomb.bombPosition.z;
		auto color
			= bomb.bombState == BombData::State::DROPPED ? droppedBombColor
			: bomb.bombState == BombData::State::PLANTED
				|| bomb.bombState == BombData::State::DEFUSING
				|| bomb.bombState == BombData::State::DETONATING
				? plantedBombColor
			: defusedBombColor;
		const bool shouldDrawFlash
			= bomb.bombState == BombData::State::PLANTED || bomb.bombState == BombData::State::DEFUSING
				? (
					bomb.bombTimeLeft < 1000
					|| std::ranges::upper_bound(
						flashTimes, std::min(40000, bomb.bombTimeLeft), std::ranges::greater()
					)[-1] - bomb.bombTimeLeft < 125
				)
				: (
					bomb.bombState == BombData::State::DETONATING
					&& bomb.bombTimeLeft * 22 / 1000 % 2 == 1
				);
		const auto flashColor
			= bomb.bombState == BombData::State::DETONATING || bomb.bombTimeLeft < 1000
				? bombWhiteFlashColor : bombRedFlashColor;
		auto drawBomb = [
			&transform, &renderTarget, &spriteBatch, &drawIcon, &commitIconDraws,
			shouldDrawFlash, flashColor
		](const float x, const float y, const D2D1_COLOR_F &color) {
			drawIcon(IconStorage::INDEX_C4, x, y, 8, color);
			if (shouldDrawFlash) drawIcon(IconStorage::INDEX_LED, x-2, y-1, 12, flashColor);
		};
		if (map.hasLowerLevel) {
			if (z >= map.levelSeparationTop) {
				drawBomb(x, y, color);
			} else if (z > map.levelSeparationBottom) {
				color.a = (z - map.levelSeparationBottom) / map.levelTransitionRange;
				drawBomb(x, y, color);
				drawBomb(x + lowerLevelOffsetX, y + lowerLevelOffsetY, color);
			} else {
				drawBomb(x + lowerLevelOffsetX, y + lowerLevelOffsetY, color);
			}
		} else {
			drawBomb(x, y, color);
		}
	}
	commitIconDraws();

	// Draw alive players on top.
	for (int i = 0; i != 10; ++i) {
		const auto &player = players[i];
		if (player && player->health != 0) {
			if (!player->team && player->hasC4OrDefuseKit) bombCarrierIndex = i;
			else if (i != activePlayerIndex) drawPlayerMarkerSet(i, 1.f);
		}
	}
	// Put the bomb carrier then the active player to the top for ease of viewing.
	if (bombCarrierIndex != -1 && bombCarrierIndex != activePlayerIndex)
		drawPlayerMarkerSet(bombCarrierIndex, 1.f);
	if (activePlayerIndex != -1)
		drawPlayerMarkerSet(activePlayerIndex, 2.f);

	// Draw trails.
	winrt::com_ptr<ID2D1SolidColorBrush> trailBrush;
	renderTarget.CreateSolidColorBrush({}, trailBrush.put());
	winrt::com_ptr<ID2D1PathGeometry> pathGeometry;
	const float mapSeparationMiddleY = (map.levelSeparationTop + map.levelSeparationBottom) / 2.f;
	for (const auto &entry : trails) {
		const auto &trail = entry.second;
		D2D1_COLOR_F color = trail.color;
		color.a *= std::min(trail.timeLeft, trail.fadeTime) / static_cast<float>(trail.fadeTime);
		trailBrush->SetColor(color);
		const auto &points = trail.points;
		commonResources.d2dFactory->CreatePathGeometry(pathGeometry.put());
		winrt::com_ptr<ID2D1GeometrySink> geometrySink;
		bool isCurrentlyBelow = map.hasLowerLevel && points[0].z < mapSeparationMiddleY;
		bool hasLine = false;
		D2D1_POINT_2F lineStartPoint = {
			(points[0].x - map.leftCoordinate) / effectiveScale + (isCurrentlyBelow ? lowerLevelOffsetX : 0.f),
			(map.topCoordinate - points[0].y) / effectiveScale + (isCurrentlyBelow ? lowerLevelOffsetY : 0.f)
		};
		const std::size_t pointCount = points.size();
		for (std::size_t i = 1; i < pointCount; ++i) {
			const auto &point = points[i];
			bool isNewPointBelow = map.hasLowerLevel && point.z < mapSeparationMiddleY;
			if (isNewPointBelow == isCurrentlyBelow) {
				if (!hasLine) {
					pathGeometry->Open(geometrySink.put());
					geometrySink->BeginFigure(lineStartPoint, D2D1_FIGURE_BEGIN_HOLLOW);
					hasLine = true;
				}
				geometrySink->AddLine({
					(point.x - map.leftCoordinate) / effectiveScale + (isCurrentlyBelow ? lowerLevelOffsetX : 0.f),
					(map.topCoordinate - point.y) / effectiveScale + (isCurrentlyBelow ? lowerLevelOffsetY : 0.f)
				});
			} else {
				if (hasLine) {
					geometrySink->EndFigure(D2D1_FIGURE_END_OPEN);
					geometrySink->Close();
					renderTarget.DrawGeometry(pathGeometry.get(), trailBrush.get(), 1.f, nullptr);
				}
				isCurrentlyBelow = isNewPointBelow;
				hasLine = false;
				commonResources.d2dFactory->CreatePathGeometry(pathGeometry.put());
				lineStartPoint = {
					(point.x - map.leftCoordinate) / effectiveScale + (isCurrentlyBelow ? lowerLevelOffsetX : 0.f),
					(map.topCoordinate - point.y) / effectiveScale + (isCurrentlyBelow ? lowerLevelOffsetY : 0.f)
				};
			}
		}
		if (hasLine) {
			geometrySink->EndFigure(D2D1_FIGURE_END_OPEN);
			geometrySink->Close();
			renderTarget.DrawGeometry(pathGeometry.get(), trailBrush.get(), 1.f, nullptr);
		}
	}

	// Draw thrown grenades.
	auto drawThrownGrenade = [this, &map, effectiveScale, lowerLevelOffsetX, lowerLevelOffsetY, &drawIcon](
		const GrenadesData::Grenade &grenade, const int iconIndex
	) {
		auto color = grenade.throwerFound
			? grenade.throwerTeam ? ctColor : tColor
			: neutralColor;
		const float
			x = (grenade.position.x - map.leftCoordinate) / effectiveScale,
			y = (map.topCoordinate - grenade.position.y) / effectiveScale,
			z = grenade.position.z;
		if (map.hasLowerLevel) {
			if (z >= map.levelSeparationTop) {
				drawIcon(iconIndex, x, y, 8, color);
			} else if (z > map.levelSeparationBottom) {
				color.a = (z - map.levelSeparationBottom) / map.levelTransitionRange;
				drawIcon(iconIndex, x, y, 8, color);
				color.a = 1 - color.a;
				drawIcon(iconIndex, x + lowerLevelOffsetX, y + lowerLevelOffsetY, 8, color);
			} else {
				drawIcon(iconIndex, x + lowerLevelOffsetX, y + lowerLevelOffsetY, 8, color);
			}
		} else {
			drawIcon(iconIndex, x, y, 8, color);
		}
	};
	spriteBatch->Clear();
	for (const auto &[id, grenade] : grenades.fragGrenades)
		if (grenade.explodingTime == -1) drawThrownGrenade(grenade, IconStorage::INDEX_FRAG_GRENADE);
	for (const auto &[id, grenade] : grenades.stunGrenades)
		drawThrownGrenade(grenade, IconStorage::INDEX_STUN_GRENADE);
	for (const auto &[id, grenade] : grenades.smokeGrenades)
		if (grenade.smokingTime == 0) drawThrownGrenade(grenade, IconStorage::INDEX_SMOKE_GRENADE);
	for (const auto &[id, grenade] : grenades.incendiaryGrenades) drawThrownGrenade(
		grenade,
		!grenade.throwerFound || grenade.throwerTeam
			? IconStorage::INDEX_INCENDIARY_GRENADE : IconStorage::INDEX_MOLOTOV_COCKTAIL
	);
	for (const auto &[id, grenade] : grenades.decoyGrenades)
		drawThrownGrenade(grenade, IconStorage::INDEX_DECOY_GRENADE);
	commitIconDraws();

	// Draw overlaying grenade effects.
	for (const auto &grenade : grenades.explodedDecoyGrenades) {
		const float animationValue = static_cast<float>(grenade.animationTime) / 4000;
		drawGrenadeEffects(
			grenade.position, {0.f, 0.f, 0.f, 0.4f},
			1 - animationValue, 80 / effectiveScale * (1 - std::pow(animationValue, 3.f))
		);
	}
	for (const auto &grenade : grenades.explodedStunGrenades) {
		const float longAnimationValue = static_cast<float>(grenade.animationTime) / 2000;
		drawGrenadeEffects(grenade.position, {1.f, 1.f, 1.f, 0.3f}, 1 - longAnimationValue, 120 / effectiveScale);
		const float shortAnimationValue = static_cast<float>(grenade.animationTime) / 250;
		drawGrenadeEffects(
			grenade.position, {1.f, 1.f, 1.f, 0.8f},
			1 - shortAnimationValue, 400 / effectiveScale * (1 - std::pow(shortAnimationValue, 3.f))
		);
	}
	for (const auto &entry : grenades.smokeGrenades) {
		const auto &grenade = entry.second;
		if (grenade.smokingTime < 21500) drawGrenadeEffects(
			grenade.position,
			grenade.throwerFound
				? grenade.throwerTeam ? ctSmokeColor : tSmokeColor
				: neutralSmokeColor,
			grenade.smokingTime < 750 ? grenade.smokingTime / 750.f
			: grenade.smokingTime > 18500 ? (21500 - grenade.smokingTime) / 3000.f
			: 1,
			144 / effectiveScale * (grenade.smokingTime < 300 ? grenade.smokingTime / 300.f : 1)
		);
	}
	for (const auto &entry : grenades.fragGrenades) {
		const auto &grenade = entry.second;
		if (grenade.explodingTime != -1 && grenade.explodingTime < 2000) {
			const float animationValue = grenade.explodingTime / 2000.f;
			drawGrenadeEffects(
				grenade.position, {0, 0, 0, 0.8f},
				1 - animationValue, 360 / effectiveScale
			);
		}
	}

	// Draw the bomb explision.
	if (bomb.bombState == BombData::State::EXPLODED && bomb.bombTimeLeft < 4000) {
		float
			x = (bomb.bombPosition.x - map.leftCoordinate) / effectiveScale,
			y = (map.topCoordinate - bomb.bombPosition.y) / effectiveScale;
		auto drawCircle = [&renderTarget, &bomb](
			const float x, const float y, const float maxRadius, const float animationValue
		) {
			winrt::com_ptr<ID2D1SolidColorBrush> brush;
			renderTarget.CreateSolidColorBrush({1, 1, 1, 1 - animationValue}, brush.put());
			const float radius = maxRadius * animationValue;
			renderTarget.FillEllipse({{x, y}, radius, radius}, brush.get());
		};
		// Always draw the explosion on both levels as the bomb doesn't deal damage only on the level it is on.
		const float
			outerAnimationValue = explosionOuterAnimation.getValue(static_cast<float>(bomb.bombTimeLeft)),
			innerAnimationValue = explosionInnerAnimation.getValue(static_cast<float>(bomb.bombTimeLeft));
		drawCircle(x, y, 60, outerAnimationValue);
		drawCircle(x, y, 50, innerAnimationValue);
		if (map.hasLowerLevel) {
			x += lowerLevelOffsetX;
			y += lowerLevelOffsetY;
			drawCircle(x, y, 60, outerAnimationValue);
			drawCircle(x, y, 50, innerAnimationValue);
		}
	}

	renderTarget.SetTransform(D2D1::Matrix3x2F::Identity());
}

} // namespace CsgoHud