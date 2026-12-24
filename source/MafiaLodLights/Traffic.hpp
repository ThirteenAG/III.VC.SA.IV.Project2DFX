struct RoadGraph
{
    using Edge = DistantTraffic::Edge;
    using Node = DistantTraffic::Node;
    static inline std::vector<std::vector<Edge>> links;
    static inline std::vector<Point> raisedBridges;
    static inline Point forward{};
    static bool Valid(const Edge& edge)
    {
        if (edge.to >= links.size())
            return false;
        for (auto bridge : raisedBridges)
        {
            float dx = bridge.x - edge.position.x, dz = bridge.z - edge.position.y;
            if (dx * dx + dz * dz < 65 * 65)
                return false;
        }
        return true;
    }
    static Node RandomNode(uint32_t value)
    {
        return links.empty() ? DistantTraffic::InvalidNode : value % static_cast<Node>(links.size());
    }
    static size_t Outgoing(Node from, std::array<Edge, 16>& out)
    {
        if (from >= links.size())
            return 0;
        size_t n = 0;
        for (const auto& edge : links[from])
            if (n < out.size() && Valid(edge))
                out[n++] = edge;
        return n;
    }
    static bool SpawnAllowed(const Edge&)
    {
        return true;
    }
    static void Hide(uint32_t)
    {
    }
};

struct VehicleAppearance
{
    float fade{};
    uint8_t paint{};
    bool appearanceSet{};
};
DistantTraffic::Simulation<RoadGraph, VehicleAppearance, true> traffic;
DistantTraffic::RealCars realCars;
std::vector<std::pair<Point, Point>> ships;
std::vector<Vertex> bodies;
// A course of the game's steamers through the harbor or the river, with room for a ship on it.
// Small boats go up and down along it wherever a mission has the steamers.
struct WaterRoute
{
    std::vector<CVector> points;
    float length{};

    explicit WaterRoute(std::span<const std::array<short, 2>> course)
    {
        for (const auto& p : course)
        {
            const CVector next{static_cast<float>(p[0]), static_cast<float>(p[1]), -7.1f};
            if (!points.empty())
                length += (next - points.back()).Magnitude();
            points.push_back(next);
        }
    }
    CVector At(float distance) const
    {
        for (size_t i = 1; i < points.size(); ++i)
        {
            const auto segment = points[i] - points[i - 1];
            const float size = segment.Magnitude();
            if (distance <= size || i + 1 == points.size())
                return points[i - 1] + segment * (distance / size);
            distance -= size;
        }
        return points.back();
    }
};

uintptr_t roadIdentity;
unsigned lastTrafficTick, lastSurvey;
size_t trafficDensity;
Point ambientColor{}, sunColor{}, sunDirection{};

CVector RoadPoint(Point p)
{
    return {p.x, p.z, p.y};
}
Point EnginePoint(CVector p)
{
    return {p.x, p.z, p.y};
}

void BuildRoads(uintptr_t roads)
{
    RoadGraph::links.clear();
    traffic.Clear();
    ships.clear();
    lastSurvey = lastTrafficTick = 0;
    trafficDensity = 0;
    if (!roads)
        return;
    auto crossings = Field<GameVector>(roads, 4), nodes = Field<GameVector>(roads, 20);
    const auto nc = crossings.Count(236), nn = nodes.Count(24);
    if (!nc || nc >= 0x8000 || nn >= 0x8000)
        return;
    RoadGraph::links.resize(nc + nn);
    auto id = [&](uint16_t file) -> size_t { return file & 0x8000 ? nc + (file & 0x7fff) : file; };
    auto record = [&](size_t n) { return n < nc ? crossings.first + 236 * n : nodes.first + 24 * (n - nc); };
    for (size_t cross = 0; cross < nc; ++cross)
    {
        auto start = record(cross);
        for (unsigned side = 0; side < 4; ++side)
        {
            auto lane = start + 28 + 52 * side;
            size_t destination = Field<uint16_t>(lane, 0);
            if (destination >= nc || destination == cross)
                continue;
            unsigned lanes = 0;
            float width = 4, inside = 0;
            for (unsigned l = 0; l < 4; ++l)
            {
                auto data = lane + 20 + l * 8;
                if (Field<uint8_t>(data, 2) == 2)
                {
                    ++lanes;
                    width = Field<float>(data, 4);
                }
                else if (!lanes && Field<uint8_t>(data, 2) == 1)
                    inside += Field<float>(data, 4);
            }
            if (!lanes || width < 1 || width > 10)
                continue;
            size_t from = cross, to = id(Field<uint16_t>(start, 20 + side * 2));
            for (size_t step = 0; step <= nn && to < nc + nn && from != to; ++step)
            {
                auto a = RoadPoint(Field<Point>(record(from), 0)), b = RoadPoint(Field<Point>(record(to), 0));
                auto dir = b - a;
                if (dir.Magnitude() < .01f)
                    break;
                dir.Normalise();
                DistantTraffic::Edge edge;
                edge.from = static_cast<uint32_t>(from);
                edge.to = static_cast<uint32_t>(to);
                edge.position = (a + b) * .5f;
                edge.direction = dir;
                edge.lanes = lanes;
                edge.laneWidth = width;
                edge.laneOffset = .5f + inside / width;
                edge.speed = std::clamp(Field<float>(start, 16), 4.f, 20.f);
                if (to == destination && Field<bool>(record(to), 12))
                    edge.signal = std::abs(dir.x) > std::abs(dir.y) ? 1 : 2;
                RoadGraph::links[from].push_back(edge);
                if (to < nc)
                    break;
                auto node = record(to);
                size_t p = id(Field<uint16_t>(node, 16)), q = id(Field<uint16_t>(node, 18));
                if (p != from && q != from)
                    break;
                size_t next = p == from ? q : p;
                from = to;
                to = next;
            }
        }
    }
}

void SurveyTraffic(uintptr_t sector, uintptr_t roads, uintptr_t game)
{
    realCars.positions.clear();
    ships.clear();
    RoadGraph::raisedBridges.clear();
    ambientColor = {};
    sunColor = {};
    for (auto frame = Field<uintptr_t>(sector, 0x124); frame; frame = Field<uintptr_t>(frame, 0x12c))
    {
        if (!(Field<unsigned>(frame, 0xac) & 1))
            continue;
        auto type = Field<unsigned>(frame, 0x110);
        if (type == 2)
        {
            auto kind = Field<unsigned>(frame, 0x154);
            auto color = Field<Point>(frame, 0x15c);
            float power = Field<float>(frame, 0x158);
            if (kind == 4)
                ambientColor = {color.x * power, color.y * power, color.z * power};
            if (kind == 3)
            {
                sunColor = {color.x * power, color.y * power, color.z * power};
                sunDirection = Field<Point>(frame, 0x30);
            }
        }
        if (type != 9)
            continue;
        auto* n = Field<const char*>(frame, 0x100);
        if (!n)
            continue;
        std::string_view name(n);
        if (name != "traffic_element" && name != "most_parnik")
            continue;
        if (!(Field<unsigned>(frame, 0xac) & 0x20))
            updateWorld(frame);
        auto location = Field<Point>(frame, 0x40);
        if (name == "most_parnik")
            ships.emplace_back(location, Field<Point>(frame, 0x30));
        else
            realCars.positions.push_back(RoadPoint(location));
    }
    const auto actors = Field<GameVector>(game, 0xec);
    for (auto i = actors.first; i < actors.last; i += 4)
    {
        auto actor = Field<uintptr_t>(i, 0);
        if (!actor)
            continue;
        const auto type = Field<int>(actor, 16);
        if (type == 4)
            realCars.positions.push_back(RoadPoint(Field<Point>(actor, 0x24)));
        if (type == 20)
        {
            auto leaf = Field<uintptr_t>(actor, 0x68);
            if (leaf)
            {
                auto p = Field<Point>(leaf, 0x40);
                if (Field<int>(actor, 0x144) != 0)
                    RoadGraph::raisedBridges.push_back(p);
            }
        }
    }
    const auto crossings = Field<GameVector>(roads, 4);
    trafficDensity = 0;
    for (auto cross = crossings.first; cross < crossings.last; cross += 236)
        for (unsigned j = 0; j < 4; ++j)
            trafficDensity += std::max<int>(0, Field<int16_t>(cross, 28 + j * 52 + 16));
}

// A distant car or boat covers a few dozen pixels at most. Merging the vertices of each small cell
// keeps its outline and drops the detail that would be finer than a pixel.
struct DistantBody : DistantCarMesh::Geometry
{
    DistantBody(const DistantCarMesh::Geometry& full, float cell)
    {
        std::map<std::array<int, 6>, short> merged;
        std::vector<short> remap;
        std::vector<float> shared;
        for (const auto& vertex : full.vertices)
        {
            auto at = [&](float value) { return static_cast<int>(std::floor(value / cell)); };
            const auto& n = vertex.normal;
            const float ax = std::abs(n.x), ay = std::abs(n.y), az = std::abs(n.z);
            const int side = ax >= ay && ax >= az ? (n.x > 0 ? 0 : 1) : ay >= az ? (n.y > 0 ? 2 : 3) : (n.z > 0 ? 4 : 5);
            const std::array<int, 6> key{ at(vertex.position.x), at(vertex.position.y), at(vertex.position.z), side,
                                          static_cast<int>(vertex.material), static_cast<int>(vertex.color) };
            auto [entry, added] = merged.try_emplace(key, static_cast<short>(vertices.size()));
            if (added)
            {
                vertices.push_back(vertex);
                shared.push_back(1.0f);
            }
            else
            {
                vertices[entry->second].position += vertex.position;
                vertices[entry->second].normal += vertex.normal;
                shared[entry->second] += 1.0f;
            }
            remap.push_back(entry->second);
        }
        for (size_t i = 0; i < vertices.size(); ++i)
        {
            vertices[i].position = vertices[i].position * (1.0f / shared[i]);
            vertices[i].normal.Normalise();
        }
        std::set<std::array<short, 3>> known;
        for (size_t i = 0; i + 2 < full.indices.size(); i += 3)
        {
            const std::array<short, 3> face{ remap[full.indices[i]], remap[full.indices[i + 1]], remap[full.indices[i + 2]] };
            if (face[0] == face[1] || face[1] == face[2] || face[0] == face[2])
                continue;
            auto sorted = face;
            std::sort(sorted.begin(), sorted.end());
            if (known.insert(sorted).second)
                for (short index : face)
                    indices.push_back(index);
        }
    }
};

void VehicleBody(const DistantCarMesh::Geometry& mesh, Point origin, CVector dir, DWORD paint, float fade, float fog,
                 DWORD fogColor, const float* matrix, const D3DVIEWPORT8& view)
{
    using namespace DistantCarMesh;
    const auto right = Point{dir.y, 0, -dir.x};
    const auto forward = EnginePoint(dir);
    // Everything that is the same for the whole vehicle is worked out once, in the vehicle's own space.
    auto local = [&](Point v)
    { return CVector(right.x * v.x + right.z * v.z, forward.x * v.x + forward.y * v.y + forward.z * v.z, v.y); };
    const auto sun = local(sunDirection);
    float across[4], along[4], up[4], base[4];
    for (int k = 0; k < 4; ++k)
    {
        across[k] = right.x * matrix[k] + right.z * matrix[k + 8];
        along[k] = forward.x * matrix[k] + forward.y * matrix[k + 4] + forward.z * matrix[k + 8];
        up[k] = matrix[k + 4];
        base[k] = origin.x * matrix[k] + origin.y * matrix[k + 4] + origin.z * matrix[k + 8] + matrix[k + 12];
    }
    const float ambient[3]{ ambientColor.x, ambientColor.y, ambientColor.z }, direct[3]{ sunColor.x, sunColor.y, sunColor.z };
    float fogged[3];
    for (int c = 0; c < 3; ++c)
        fogged[c] = static_cast<float>((fogColor >> (16 - 8 * c)) & 255) * fog;
    const DWORD alpha = static_cast<DWORD>(255 * fade) << 24;
    const float width = view.Width * .5f, height = view.Height * .5f, depth = view.MaxZ - view.MinZ;
    static std::vector<Vertex> projected;
    projected.resize(mesh.vertices.size());
    for (size_t i = 0; i < projected.size(); ++i)
    {
        const auto& v = mesh.vertices[i];
        auto coord = [&](int k) { return v.position.x * across[k] + v.position.y * along[k] + v.position.z * up[k] + base[k]; };
        const float w = coord(3);
        if (w < 1)
            return;
        constexpr DWORD materials[]{0, 0x2C3E49, 0x171819, 0x878B8C, 0xC6B992, 0x80201B};
        const DWORD color = v.material == Paint ? paint : v.material == BoatHull ? v.color : materials[v.material];
        const float diffuse = std::max(0.f, -(v.normal.x * sun.x + v.normal.y * sun.y + v.normal.z * sun.z));
        DWORD rgb = 0;
        for (int c = 0; c < 3; ++c)
        {
            const int shift = 16 - 8 * c;
            const float light = std::min(1.f, std::max(0.f, ambient[c] + direct[c] * diffuse));
            rgb |= static_cast<DWORD>(static_cast<int>(static_cast<float>((color >> shift) & 255) * light * (1.f - fog) + fogged[c])) << shift;
        }
        const float over = 1 / w;
        projected[i] = {view.X + (1 + coord(0) * over) * width - .5f, view.Y + (1 - coord(1) * over) * height - .5f,
                        view.MinZ + coord(2) * over * depth, over, rgb | alpha};
    }
    for (auto index : mesh.indices)
        bodies.push_back(projected[index]);
}

void ProjectTraffic(uintptr_t world, uintptr_t game, uintptr_t sector, uintptr_t camera, bool night, int mode,
                    const D3DVIEWPORT8& view, float fogStart, float fogRange, float size, float limit, DWORD fogColor)
{
    const auto roads = Field<uintptr_t>(world, 0x30);
    const auto tick = Field<unsigned>(game, 0x2b0c);
    if (roadIdentity != roads || tick < lastTrafficTick)
    {
        BuildRoads(roads);
        roadIdentity = roads;
    }
    if (!roads || RoadGraph::links.empty())
        return;
    const auto eye = Field<Point>(camera, 0x40);
    RoadGraph::forward = Field<Point>(camera, 0x30);
    if (!lastSurvey || tick - lastSurvey > 250)
    {
        SurveyTraffic(sector, roads, game);
        lastSurvey = tick;
    }
    if (tick != lastTrafficTick)
    {
        const auto heads = Field<GameVector>(game, 0x1a4);
        std::array<bool, 2> stopped{};
        for (auto e = heads.first; e < heads.last; e += 20)
        {
            auto phase = Field<uintptr_t>(e, 16), green = Field<uintptr_t>(e, 12);
            if (green && (phase == game + 0x19c || phase == game + 0x1a0))
                stopped[phase == game + 0x1a0] = !(Field<unsigned>(green, 0xac) & 1);
        }
        traffic.SetSignals(stopped[0], stopped[1]);
        traffic.Update(std::min(tick - lastTrafficTick, 200u) * .001f, 400, std::min(1.f, trafficDensity / 32.f),
                       RoadPoint(eye), std::min(limit, 1000.f));
        lastTrafficTick = tick;
    }
    const auto* matrix = &Field<float>(camera, 0x1e4);
    const auto* proj = &Field<float>(camera, 0x1a4);
    auto draw = [&](CVector location, CVector dir, bool boat, float opacity, unsigned paint)
    {
        auto p = EnginePoint(location);
        auto coord = [&](int i)
        { return p.x * matrix[i] + p.y * matrix[i + 4] + p.z * matrix[i + 8] + matrix[i + 12]; };
        float w = coord(3);
        if (w < 100 || w > limit || std::abs(coord(0)) > w * 1.04f || std::abs(coord(1)) > w * 1.04f)
            return;
        float dist = (RoadPoint(eye) - location).Magnitude();
        float nearDistance = boat ? 120.f : 175.f;
        float fade =
            opacity * std::clamp((dist - nearDistance) / 90.f, 0.f, 1.f) * std::clamp((limit - dist) / 100.f, 0.f, 1.f);
        if (!boat)
            fade *= realCars.Fade(location);
        if (fade < .01f)
            return;
        static const DistantBody carMesh(DistantCarMesh::Mesh(), 0.35f);
        static const DistantBody boatMesh(DistantBoatMesh::Mesh(), 0.35f);
        static constexpr DWORD paints[] = {0x454738, 0x383B40, 0x4B3030, 0x283831, 0x554838,
                                           0x504E46, 0x293844, 0x333333, 0x595449, 0x3C4440};
        // In the waves only the lamps of a far vehicle can be made out
        const bool reflection = std::abs(proj[6]) > 0.0001f;
        if (mode == 2 && (!reflection || w < 350.f))
            VehicleBody(boat ? boatMesh : carMesh, p, dir,
                        paints[paint % 10], fade, std::clamp((w - fogStart) / fogRange, 0.f, 1.f), fogColor, matrix,
                        view);
        if (!night)
            return;
        auto lamp = [&](float along, float across, float height, DWORD tint, float strength)
        {
            const Point lens{p.x + dir.x * along + dir.y * across, p.y + height, p.z + dir.y * along - dir.x * across};
            auto scaled = [&](unsigned shift) { return static_cast<DWORD>(((tint >> shift) & 255) * strength) << shift; };
            Project({lens, 1, scaled(16) | scaled(8) | scaled(0)}, matrix, proj, view, fogStart, fogRange, size * .55f,
                    limit);
        };
        const float facing = ((eye.x - p.x) * dir.x + (eye.z - p.z) * dir.y) / dist;
        if (boat)
        {
            // A white light above the cabin seen from all around, red to port and green to starboard, each seen from
            // ahead and from its own side
            const float side = ((eye.x - p.x) * dir.y - (eye.z - p.z) * dir.x) / dist;
            const float ahead = fade * std::clamp((facing + .4f) * 5.f, 0.f, 1.f);
            lamp(-.5f, 0.f, 2.9f, 0xDDC79A, fade);
            lamp(3.5f, -1.25f, 1.55f, 0x9B2416, ahead * std::clamp(.5f - side * 5.f, 0.f, 1.f));
            lamp(3.5f, 1.25f, 1.55f, 0x1E8A3C, ahead * std::clamp(.5f + side * 5.f, 0.f, 1.f));
            return;
        }
        const float lampFade = fade * std::clamp(std::abs(facing) * 2.0f, 0.0f, 1.0f);
        // Keep the lens just outside the sedan's bumper, as in the shared car renderer.
        for (float across : {-.70f, .70f})
            lamp(facing > 0.f ? 2.42f : -2.42f, across, .74f, facing > 0.f ? 0xDDBD8A : 0x9B2416, lampFade);
    };
    if (trafficDensity)
        for (const auto& car : traffic.cars)
        {
            if (!car.m_bActive)
                continue;
            auto pos = traffic.RenderPosition(car);
            pos.z -= .55f;
            draw(pos, traffic.RenderDirection(car), false, car.m_visual.fade, car.m_visual.paint);
        }
    if (ships.empty())
        return;
    static const std::array routes{WaterRoute(WaterCourses::upriver), WaterRoute(WaterCourses::downriver), WaterRoute(WaterCourses::harbor)};
    constexpr float spacing = 320.f, speed = 4.f;
    const float way = std::fmod(tick * .001f * speed, spacing * 1024.f);
    for (const auto& route : routes)
    {
        // The river has a lane for each direction, the harbor's boats keep to the right of a single one
        const int directions = &route == &routes.back() ? 2 : 1;
        const float lane = directions == 2 ? 5.f : 0.f;
        const int count = static_cast<int>(route.length / spacing);
        const float loop = count * spacing;
        for (int i = 0; i < count * directions; ++i)
        {
            const float side = directions == 2 && i & 1 ? -1.f : 1.f;
            const float start = (i / directions) * spacing + (i * 73 % 110);
            float along = std::fmod(start + side * way, loop);
            if (along < 0.f)
                along += loop;
            const auto place = route.At(along);
            if ((place - RoadPoint(eye)).Magnitude() > limit)
                continue;
            auto heading = route.At(std::min(along + 8.f, loop)) - route.At(std::max(along - 8.f, 0.f));
            heading = heading * side;
            heading.Normalise();
            const CVector position = place + CVector{heading.y, -heading.x, 0.f} * lane;
            float opacity = std::clamp(std::min(along, loop - along) / 60.f, 0.f, 1.f);
            // A steamer is 95 m long
            for (const auto& ship : ships)
                opacity = std::min(opacity, std::clamp(((position - RoadPoint(ship.first)).Magnitude2D() - 70.f) / 30.f, 0.f, 1.f));
            if (opacity > 0.f)
                draw(position, heading, true, opacity, i);
        }
    }
}
