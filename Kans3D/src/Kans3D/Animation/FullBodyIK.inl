// Included inside Kans by DeformationComponents.cpp. Scratch belongs to one runtime slot.
struct BodySolver
{
    struct Goal
    {
        int       Joint = -1;
        glm::vec3 Point {0};
        glm::quat Rotation {1, 0, 0, 0};
    };
    std::vector<Goal>           Goals;
    std::vector<IKResidual>     Residuals;
    glm::vec3                   RootWorld {0};
    int                         RootIndex = -1;
    std::vector<JointTransform> Original, Best;
    std::vector<float>          Mobility;
    std::vector<uint8_t>        OnPath;
    std::vector<glm::quat>      Orientation;
    std::vector<size_t>         Columns, Offsets;
    std::vector<glm::vec3>      Rows, Step;
    std::vector<double>         Matrix, Error, Ridge;
    std::vector<int>            Priorities;
    std::vector<glm::vec3>      Basis;
    std::vector<double>         Costs, BestCosts;
    // Remove directions used by higher priority tasks. Reorthogonalize when
    // extending the basis so dependent targets don't consume extra DOFs.
    void Project(glm::vec3* row, size_t width)
    {
        for (size_t start = 0; start < Basis.size(); start += width)
        {
            float dot = 0;
            for (size_t j = 0; j < width; ++j)
                dot += glm::dot(row[j], Basis[start + j]);
            for (size_t j = 0; j < width; ++j)
                row[j] -= dot * Basis[start + j];
        }
    }
    void Protect(size_t width)
    {
        for (size_t start = 0; start < Rows.size(); start += width)
        {
            auto* row = &Rows[start];
            Project(row, width);
            Project(row, width);
            float length2 = 0;
            for (size_t j = 0; j < width; ++j)
                length2 += glm::dot(row[j], row[j]);
            if (length2 > 1e-10f)
                for (size_t j = 0; j < width; ++j)
                    Basis.push_back(row[j] / std::sqrt(length2));
        }
    }

    static glm::vec3 LogRotation(glm::quat q)
    {
        if (q.w < 0)
            q = -q;
        glm::vec3 v(q.x, q.y, q.z);
        float     length = glm::length(v);
        return length < 1e-7f ? 2.f * v : v * (2.f * std::atan2(length, q.w) / length);
    }
    // Solve (J M J^T + D) y = error by Cholesky. J is stored with sqrt(M)
    // folded into its columns. Double precision keeps coincident goals well conditioned.
    void LinearStep(size_t width)
    {
        size_t n = Error.size();
        Matrix.resize(n * n);
        for (size_t i = 0; i < n; ++i)
        {
            auto* a = &Rows[i * width];
            auto* l = &Matrix[i * n];
            for (size_t j = 0; j <= i; ++j)
            {
                auto*  b   = &Rows[j * width];
                auto*  r   = &Matrix[j * n];
                double sum = 0;
                for (size_t c = Offsets[i]; c < Offsets[i + 1]; ++c)
                {
                    size_t k = Columns[c];
                    sum += double(a[k].x) * b[k].x + double(a[k].y) * b[k].y + double(a[k].z) * b[k].z;
                }
                for (size_t k = 0; k < j; ++k)
                    sum -= l[k] * r[k];
                if (i == j)
                    l[i] = 1 / std::sqrt(std::max(1e-14, sum + Ridge[i]));
                else
                {
                    l[j] = sum * r[j];
                    Error[i] -= l[j] * Error[j];
                }
            }
            Error[i] *= l[i];
        }

        for (size_t i = n; i-- > 0;)
        {
            for (size_t j = i + 1; j < n; ++j)
                Error[i] -= Matrix[j * n + i] * Error[j];
            Error[i] *= Matrix[i * n + i];
        }
        for (size_t k = 0; k < width; ++k)
        {
            glm::dvec3 step(0);
            for (size_t i = 0; i < n; ++i)
                step += glm::dvec3(Rows[i * width + k]) * Error[i];
            Step[k] += glm::vec3(step);
        }
    }
    void Solve(const SkeletonData&               sk,
               AnimationPose&                    pose,
               const FullBodyIK&                 body,
               float                             weight,
               const glm::mat4&                  world,
               const Animator::IKEntityResolver& resolver,
               IKLimitBinding*                   limits)
    {
        int root = body.Root.empty() ? -1 : sk.FindJoint(body.Root);
        if (root < 0 || body.Effectors.empty() || body.Effectors.size() > 128)
            return;
        auto&        s           = body.Settings;
        const int    count       = int(pose.Local.size());
        const size_t width       = count + 1;
        auto         parent      = [&](int j) { return sk.Joints[j].Parent; };
        auto         worldPoint  = [&](int j) { return glm::vec3(world * pose.Model[j][3]); };
        auto         orientation = [&](int j) { return JointTransform::FromMatrix(world * pose.Model[j]).Rotation; };
        auto         unit        = [](float v) { return std::clamp(v, 0.f, 1.f); };
        Original                 = pose.Local;
        // A timeline can turn on rotation channels or wake dormant goals.
        // Size for all six rows up front, including priority projection scratch.
        const size_t capacity = 6 * body.Effectors.size();
        Rows.reserve(capacity * width);
        Columns.reserve(capacity * width);
        Offsets.reserve(capacity + 1);
        Orientation.resize(count);
        OnPath.assign(count, 0);
        Basis.reserve(capacity * width);
        Matrix.reserve(capacity * capacity);
        Error.reserve(capacity);
        Ridge.reserve(capacity);
        Priorities.reserve(body.Effectors.size());
        Costs.reserve(body.Effectors.size());
        BestCosts.reserve(body.Effectors.size());
        Goals.assign(body.Effectors.size(), {});
        Residuals.resize(Goals.size());
        Mobility.assign(width, 0);
        Priorities.clear();
        for (size_t i = 0; i < Goals.size(); ++i)
        {
            auto& e   = body.Effectors[i];
            int   tip = e.Joint.empty() ? -1 : sk.FindJoint(e.Joint);
            int   j   = tip;
            while (j > root)
                j = parent(j);
            if (j != root)
                continue;
            auto& g = Goals[i];
            auto& t = e.Target;
            if (!t.Joint.empty() || t.Entity)
            {
                glm::mat4 m(1);
                if (!t.Joint.empty())
                {
                    int target = sk.FindJoint(t.Joint);
                    if (target < 0)
                        continue;
                    m = world * pose.Model[target];
                }
                else if (!resolver || !resolver(t.Entity, m))
                    continue;
                if (!std::isfinite(glm::determinant(m)) || std::abs(glm::determinant(m)) < 1e-7f)
                    continue;
                g.Point    = glm::vec3(m[3]);
                g.Rotation = JointTransform::FromMatrix(m).Rotation;
            }
            else
            {
                g.Point    = t.Position;
                g.Rotation = t.Rotation;
            }
            if (!std::isfinite(glm::dot(g.Point, g.Point)) || !std::isfinite(glm::dot(g.Rotation, g.Rotation)) ||
                glm::dot(g.Rotation, g.Rotation) < 1e-12f)
                continue;
            g.Rotation = glm::normalize(g.Rotation);
            g.Joint    = tip;
            if (e.PositionWeight <= 0 && e.RotationWeight <= 0)
                continue;
            Priorities.push_back(e.Priority);
            // The distal pivot can aim even when the rest of the chain cannot pull.
            for (j = tip; j >= root; j = parent(j))
            {
                OnPath[j]   = 1;
                bool distal = j == tip ? e.RotationWeight > 0 : (j == parent(tip) && j != root && e.PositionWeight > 0);
                if (j != tip || distal)
                    Mobility[j] = std::max(Mobility[j], distal ? 1.f : unit(e.PullChain));
            }
            if (e.PositionWeight > 0)
                Mobility[count] = std::max(Mobility[count], unit(e.PullChain));
        }
        std::sort(Priorities.begin(), Priorities.end(), std::greater<int>());
        Priorities.erase(std::unique(Priorities.begin(), Priorities.end()), Priorities.end());
        float freedom = s.RootMode == IKRootMode::Pinned ? 0.f : 1 - unit(s.RootStiffness);
        Mobility[root] *= freedom;
        Mobility[count] *= freedom;
        for (auto& entry : s.Stiffness)
        {
            int j = sk.FindJoint(entry.Joint);
            if (j >= root)
                Mobility[j] *= 1 - unit(entry.Rotation);
        }
        auto project = [&](int j) {
            if (limits)
                limits[j].Apply(sk, pose, j);
        };
        // A hinge has one Jacobian column. Suppress locked directions before
        // solving, then let CA1 project the finite step onto the allowed arc.
        auto tangent = [&](int j, glm::vec3 v) {
            if (!limits || !limits[j].Limit)
                return v;
            const auto& l         = *limits[j].Limit;
            int         p         = parent(j);
            auto        reference = (p < 0 ? JointTransform::FromMatrix(world).Rotation : orientation(p)) *
                                    sk.Joints[j].RestLocal.Rotation * l.ReferenceRotation;
            auto        local     = glm::inverse(reference) * v;
            if (l.Mode == IKLimitMode::PerAxis)
            {
                for (int a = 0; a < 3; ++a)
                    if (l.Axes[a].Mode == IKAxisMode::Locked)
                        local[a] = 0;
            }
            else if (l.Swing == glm::vec2(0))
            {
                auto axis = l.TwistAxis.value_or(limits[j].Child);
                local     = glm::dot(local, axis) * axis;
            }
            return reference * local;
        };
        // Seed the otherwise singular straight-chain configuration only during compression.
        for (auto& h : s.Hints)
        {
            int j = sk.FindJoint(h.Joint);
            if (j <= root || !Mobility[j] || glm::length(h.Axis) < 1e-6f)
                continue;
            for (size_t i = 0; i < Goals.size(); ++i)
            {
                auto& g = Goals[i];
                if (g.Joint <= j || body.Effectors[i].PositionWeight <= 0)
                    continue;
                int p = g.Joint;
                while (p > j)
                    p = parent(p);
                auto  base        = worldPoint(parent(j));
                float compression = glm::length(worldPoint(g.Joint) - base) - glm::length(g.Point - base);
                if (p == j && compression > 0)
                {
                    pose.Local[j].Rotation *=
                        glm::angleAxis(h.Angle * Mobility[j] * std::min(1.f, compression * 10), glm::normalize(h.Axis));
                    project(j);
                    break;
                }
            }
        }
        // With a fixed base, a target outside a chain's reach can pull it
        // straight but cannot stretch it. A radial error past that sphere
        // would keep reversing the bend at the singularity.
        glm::vec3 reachable(0);
        bool      constrainReach = false;
        if (Goals.size() == 1 && Goals[0].Joint > root && !Mobility[count])
        {
            const auto& g     = Goals.front();
            int         pivot = g.Joint;
            float       reach = 0;
            while (pivot > root && Mobility[parent(pivot)])
            {
                reach += glm::distance(worldPoint(pivot), worldPoint(parent(pivot)));
                pivot = parent(pivot);
            }
            auto base = worldPoint(pivot);
            if (reach > 0 && glm::distance(g.Point, base) > reach)
            {
                constrainReach = true;
                reachable      = base + glm::normalize(g.Point - base) * reach;
            }
            // Without an authored hint, break the straight-chain singularity
            // in a consistent local plane when the target lies on the chain.
            int bend = parent(g.Joint);
            if (s.Hints.empty() && bend > pivot && body.Effectors.front().PositionWeight > 0)
            {
                auto  span   = worldPoint(g.Joint) - base;
                float length = glm::length(span);
                if (length > 1e-6f && reach - length < 1e-5f && glm::distance(g.Point, base) < length &&
                    glm::length(glm::cross(span, g.Point - base)) < 1e-5f)
                {
                    auto axis = SwingBasis(glm::inverse(orientation(bend)) * (span / length));
                    pose.Local[bend].Rotation *= glm::angleAxis(.1f * Mobility[bend], axis);
                    project(bend);
                }
            }
        }
        BestCosts.assign(Priorities.size(), std::numeric_limits<double>::infinity());
        Costs.resize(Priorities.size());
        Best              = Original;
        auto frame        = parent(root) < 0 ? world : world * pose.Model[parent(root)];
        auto translation  = glm::inverse(glm::mat3(frame));
        auto baseRotation = JointTransform::FromMatrix(frame).Rotation;
        for (int iteration = 0; iteration <= std::clamp(s.Iterations, 1, 256); ++iteration)
        {
            // Only the union of the requested chains needs FK here. The
            // full model and skin palette are rebuilt once after blending.
            for (int j = root; j < count; ++j)
                if (OnPath[j])
                {
                    int p         = parent(j);
                    pose.Model[j] = p < 0 ? pose.Local[j].Matrix() : pose.Model[p] * pose.Local[j].Matrix();
                    Orientation[j] =
                        glm::normalize((j == root ? baseRotation : Orientation[p]) * pose.Local[j].Rotation);
                }
            bool done = true;
            Step.assign(width, glm::vec3(0));
            Basis.clear();
            for (size_t level = 0; level < Priorities.size(); ++level)
            {
                Columns.clear();
                Offsets.clear();
                Offsets.push_back(0);
                Rows.clear();
                Error.clear();
                Ridge.clear();
                Costs[level] = 0;
                for (size_t i = 0; i < Goals.size(); ++i)
                {
                    auto& g = Goals[i];
                    if (g.Joint < 0)
                        continue;
                    auto& e = body.Effectors[i];
                    if (e.Priority != Priorities[level])
                        continue;
                    auto point = worldPoint(g.Joint);
                    for (int rotation = 0; rotation <= 1; ++rotation)
                    {
                        float strength = unit(rotation ? e.RotationWeight : e.PositionWeight);
                        if (!strength)
                            continue;
                        auto delta =
                            rotation ? LogRotation(g.Rotation * glm::inverse(orientation(g.Joint))) : g.Point - point;
                        Costs[level] += strength * glm::dot(delta, delta);
                        done &= glm::length(delta) <= s.Tolerance;
                        if (!rotation && constrainReach)
                            delta = reachable - point;
                        int    pivot = parent(g.Joint);
                        size_t first = Rows.size();
                        Rows.resize(first + 3 * width, glm::vec3(0));
                        for (int axis = 0; axis < 3; ++axis)
                        {
                            glm::vec3 basis(0);
                            basis[axis] = 1;
                            Error.push_back(delta[axis]);
                            Ridge.push_back(.001 / strength);
                            auto* row = &Rows[first + axis * width];
                            if (!rotation && e.PullChain > 0 && Mobility[count])
                            {
                                row[count] = basis * Mobility[count];
                                if (!level)
                                    Columns.push_back(count);
                            }
                            for (int j = g.Joint; j >= root; j = parent(j))
                                if (Mobility[j] &&
                                    (e.PullChain > 0 || (rotation ? j == g.Joint : j == pivot && j != root)))
                                {
                                    if (!level)
                                        Columns.push_back(j);
                                    auto direction = rotation ? basis : glm::cross(point - worldPoint(j), basis);
                                    row[j]         = tangent(j, direction) * Mobility[j];
                                }
                            if (level)
                            {
                                for (size_t k = 0; k < width; ++k)
                                    Error.back() -= glm::dot(row[k], Step[k]);
                                Project(row, width);
                                for (size_t k = 0; k < width; ++k)
                                    Columns.push_back(k);
                            }
                            Offsets.push_back(Columns.size());
                        }
                    }
                }
                if (iteration < s.Iterations)
                {
                    LinearStep(width);
                    if (level + 1 < Priorities.size())
                        Protect(width);
                }
            }
            bool improved = false;
            for (size_t level = 0; level < Costs.size(); ++level)
            {
                double threshold = (level + 1 < Costs.size() ? double(s.Tolerance) * s.Tolerance : 0.);
                if (Costs[level] <= threshold && BestCosts[level] <= threshold)
                    continue;
                if (Costs[level] != BestCosts[level])
                {
                    improved = Costs[level] < BestCosts[level];
                    break;
                }
            }
            if (done || improved)
            {
                BestCosts = Costs;
                Best      = pose.Local;
            }
            if (done || iteration >= s.Iterations)
                break;
            for (size_t k = 0; k < width; ++k)
                Step[k] *= Mobility[k];
            float scale = 1;
            for (int j = root; j < count; ++j)
                scale = std::min(scale, .45f / std::max(.45f, glm::length(Step[j])));
            if (Mobility[count])
                pose.Local[root].Translation += translation * Step[count] * scale;
            for (int j = root; j < count; ++j)
                if (Mobility[j])
                {
                    auto  v     = Step[j] * scale;
                    float angle = glm::length(v);
                    if (angle > 1e-8f)
                    {
                        auto axis              = glm::conjugate(Orientation[j]) * (v / angle);
                        pose.Local[j].Rotation = glm::normalize(pose.Local[j].Rotation * glm::angleAxis(angle, axis));
                    }
                    project(j);
                }
        }
        pose.Local = Best;
        for (int j = root; j < count; ++j)
            if (Mobility[j] || (j == root && Mobility[count]))
            {
                if (weight < 1)
                    pose.Local[j] = BlendJoint(Original[j], pose.Local[j], weight);
                if (Mobility[j])
                    project(j);
            }
        BuildModelPose(sk, pose);
        RootIndex = root;
    }
    // Measure the visible pose, including constraints later in the list.
    void Measure(const AnimationPose& pose, const glm::mat4& world)
    {
        auto worldPoint  = [&](int j) { return glm::vec3(world * pose.Model[j][3]); };
        auto orientation = [&](int j) { return JointTransform::FromMatrix(world * pose.Model[j]).Rotation; };
        RootWorld        = worldPoint(RootIndex);
        for (size_t i = 0; i < Goals.size(); ++i)
        {
            auto& g = Goals[i];
            if (g.Joint < 0)
                continue;
            auto& r       = Residuals[i];
            r.Valid       = true;
            r.TargetWorld = g.Point;
            r.JointWorld  = worldPoint(g.Joint);
            r.Position    = glm::length(g.Point - r.JointWorld);
            r.Rotation    = glm::length(LogRotation(g.Rotation * glm::inverse(orientation(g.Joint))));
        }
    }
};
