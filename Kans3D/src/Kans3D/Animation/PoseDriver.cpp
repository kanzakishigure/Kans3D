#include "kspch.h"
#include "PoseDriver.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    namespace
    {
        glm::vec3 Unit(glm::vec3 v) { return glm::length(v) > 1e-7f ? glm::normalize(v) : glm::vec3(1, 0, 0); }
        glm::quat Rotation(glm::vec4 v)
        {
            return glm::length(v) > 1e-7f ? glm::normalize(glm::quat(v.w, v.x, v.y, v.z)) : glm::quat(1, 0, 0, 0);
        }
        double Metric(const PoseDriver& d, const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b)
        {
            double sum = 0;
            for (size_t j = 0; j < d.Inputs.size(); ++j)
            {
                const auto& i = d.Inputs[j];
                auto        x = j < a.size() ? a[j] : glm::vec4(0), y = j < b.size() ? b[j] : glm::vec4(0);
                double      delta = double(x.x) - y.x;
                // The signed twist coordinate wraps at 180 degrees. Shortest arc distance
                // is continuous there but has a cusp at antipodes. Twist itself is undefined
                // for a 180 degree swing perpendicular to the twist axis.
                if (i.Kind == PoseSource::Twist)
                    delta = std::remainder(delta, 360.);
                if (i.Kind == PoseSource::Rotation)
                {
                    auto p = glm::normalize(glm::dquat(Rotation(x))), q = glm::normalize(glm::dquat(Rotation(y)));
                    if (glm::dot(p, q) < 0)
                        q = -q;
                    delta = glm::degrees(4. * std::atan2(glm::length(p - q), glm::length(p + q)));
                }
                delta /= std::max(1e-8f, std::abs(i.Scale));
                sum += std::max(0.f, i.Weight) * delta * delta;
            }
            return std::sqrt(sum) / std::max(1e-8f, d.Radius);
        }
        bool Invert(double* a, std::vector<double>& inv, size_t n)
        {
            inv.assign(n * n, 0);
            for (size_t j = 0; j < n; j++)
                inv[j * n + j] = 1;
            for (size_t j = 0; j < n; j++)
            {
                size_t pivot = j;
                for (size_t k = j + 1; k < n; k++)
                    if (std::abs(a[k * n + j]) > std::abs(a[pivot * n + j]))
                        pivot = k;
                if (std::abs(a[pivot * n + j]) < 1e-13)
                    return false;
                for (auto* m : {a, inv.data()})
                    for (size_t k = 0; k < n; k++)
                        std::swap(m[pivot * n + k], m[j * n + k]);
                double div = a[j * n + j];
                for (auto* m : {a, inv.data()})
                    for (size_t k = 0; k < n; k++)
                        m[j * n + k] /= div;
                for (size_t row = 0; row < n; row++)
                    if (row != j)
                    {
                        double factor = a[row * n + j];
                        for (auto* m : {a, inv.data()})
                            for (size_t k = 0; k < n; k++)
                                m[row * n + k] -= factor * m[j * n + k];
                    }
            }
            return true;
        }
        void Solve(const PoseDriver& d, PoseReading& r)
        {
            const size_t n = d.Samples.size();
            r.Weights.assign(n, 0);
            r.Outputs.assign(d.Outputs.size(), 0);
            bool prior   = r.Degenerate;
            r.Degenerate = false;
            if (d.Solver == PoseSolver::Curve)
            {
                r.Kernel.clear();
                if (r.Inputs.size() == 1)
                    for (size_t k = 0; k < d.Outputs.size(); k++)
                        r.Outputs[k] = SampleAnimationTrack(d.Outputs[k].Curve, r.Inputs.front().x, 0.f);
                return;
            }
            if (!n)
            {
                r.Kernel.clear();
                return;
            }
            // Linear polyharmonic spline, augmented with its constant polynomial.
            bool   linear = d.Solver == PoseSolver::Polyharmonic;
            size_t m      = n + linear;
            auto   kernel = [&](double x) { return linear ? x : std::exp(-x * x); };
            // Keep a copy of the calibration matrix. Re-factor only after a sample
            // position or a metric setting changes. Output edits need no re-factorization.
            const size_t count   = m * m;
            bool         changed = r.Kernel.size() != count;
            r.Kernel.resize(count);
            r.Work.resize(count);
            auto* work = r.Work.data();
            std::fill_n(work, count, 1.);
            if (linear)
                work[count - 1] = 0;
            for (size_t j = 0; j < n; j++)
                for (size_t k = 0; k <= j; k++)
                    work[j * m + k] = work[k * m + j] = kernel(Metric(d, d.Samples[j].Inputs, d.Samples[k].Inputs));
            if (changed || !std::equal(work, work + count, r.Kernel.begin()))
            {
                std::copy_n(work, count, r.Kernel.begin());
                r.Degenerate = !Invert(work, r.Inverse, m);
            }
            else
                r.Degenerate = prior;
            double total = 0;
            for (size_t j = 0; j < m; j++)
            {
                double x = j == n ? 0 : Metric(d, d.Samples[j].Inputs, r.Inputs);
                if (r.Degenerate)
                {
                    if (j < n)
                        total += (r.Weights[j] = 1 / (1e-12 + x * x));
                }
                else
                    for (size_t k = 0; k < n; k++)
                        r.Weights[k] += r.Inverse[k * m + j] * (j == n ? 1 : kernel(x));
            }
            if (r.Degenerate)
                for (auto& w : r.Weights)
                    w /= total;
            for (size_t k = 0; k < r.Outputs.size(); k++)
            {
                double value = 0;
                for (size_t j = 0; j < n; j++)
                    if (k < d.Samples[j].Outputs.size())
                        value += r.Weights[j] * d.Samples[j].Outputs[k];
                r.Outputs[k] = float(value);
            }
        }
    } // namespace
    bool PoseDriverComponent::Validate()
    {
        Warning.clear();
        Order.clear();
        Stack.clear();
        auto visit = [&](auto& self, size_t index) -> bool {
            if (std::find(Order.begin(), Order.end(), index) != Order.end())
                return true;
            auto cycle = std::find(Stack.begin(), Stack.end(), index);
            if (cycle != Stack.end())
            {
                Warning = "Cycle: ";
                for (; cycle != Stack.end(); ++cycle)
                    Warning += Drivers[*cycle].Name + " -> ";
                Warning += Drivers[index].Name;
                return false;
            }
            Stack.push_back(index);
            for (auto& i : Drivers[index].Inputs)
                if (i.Kind == PoseSource::Channel)
                    for (size_t j = 0; j < Drivers.size(); j++)
                        if (Drivers[j].Name == i.Driver && !self(self, j))
                            return false;
            Stack.pop_back();
            Order.push_back(index);
            return true;
        };
        for (size_t j = 0; j < Drivers.size(); j++)
        {
            for (size_t k = 0; k < j; k++)
                if (Drivers[k].Name == Drivers[j].Name)
                {
                    Warning = "Duplicate driver: " + Drivers[j].Name;
                    return false;
                }
            if (!visit(visit, j))
                return false;
            for (size_t k = 0; k < Drivers[j].Outputs.size(); k++)
                for (size_t l = 0; l < k; l++)
                {
                    auto& name = Drivers[j].Outputs[k].Name;
                    if (!name.empty() && name == Drivers[j].Outputs[l].Name)
                    {
                        Warning = "Duplicate channel: " + name;
                        return false;
                    }
                }
        }
        return true;
    }
    void PoseDriverComponent::Evaluate(const SkeletonData& s,
                                       AnimationPose&      pose,
                                       Animator*           player,
                                       Entity*             root,
                                       Scene*              scene)
    {
        if (player)
            player->ClearDriven();
        if (!Validate())
        {
            if (root && root->HasComponent<MaterialParameterDriversComponent>())
                root->GetComponent<MaterialParameterDriversComponent>().PoseOverrides.clear();
            return;
        }
        Live.resize(Drivers.size());
        for (auto index : Order)
        {
            auto& d = Drivers[index];
            auto& r = Live[index];
            r.Inputs.assign(d.Inputs.size(), glm::vec4(0));
            r.Directions.resize(d.Inputs.size());
            for (size_t j = 0; j < d.Inputs.size(); j++)
            {
                auto& i     = d.Inputs[j];
                auto& v     = r.Inputs[j];
                auto  axis  = Unit(i.Axis);
                auto  joint = s.FindJoint(i.Joint);
                if (i.Kind == PoseSource::Parameter)
                {
                    if (player)
                        v.x = float(player->GetParameter(i.Joint).value_or(0));
                }
                else if (i.Kind == PoseSource::Channel)
                {
                    for (size_t k = 0; k < Drivers.size(); k++)
                        if (Drivers[k].Name == i.Driver)
                            for (size_t l = 0; l < Drivers[k].Outputs.size(); l++)
                                if (Drivers[k].Outputs[l].Name == i.Joint)
                                    v.x = Live[k].Outputs[l];
                }
                else if (i.Kind == PoseSource::Distance)
                {
                    auto point = [&](uint64_t id, int bone) -> glm::vec3 {
                        if (id && scene)
                        {
                            auto e = scene->GetEntityByUUID(UUID(id));
                            if (e)
                                return glm::vec3(scene->GetSpringBoneRenderTransform(e)[3]);
                        }
                        if (size_t(bone) >= pose.Model.size())
                            return {};
                        auto p = pose.Model[bone][3];
                        return glm::vec3(scene && root ? scene->GetSpringBoneRenderTransform(*root) * p : p);
                    };
                    v.x = glm::distance(point(i.EntityA, joint), point(i.EntityB, s.FindJoint(i.Other)));
                }
                else if (size_t(joint) < pose.Local.size())
                {
                    auto& local     = pose.Local[joint];
                    auto  q         = glm::normalize(glm::conjugate(i.Reference) * local.Rotation);
                    auto  direction = r.Directions[j] = q * axis;
                    switch (i.Kind)
                    {
                        case PoseSource::Swing:
                            v.x = glm::degrees(
                                std::atan2(glm::length(glm::cross(axis, direction)), glm::dot(axis, direction)));
                            break;
                        case PoseSource::Twist:
                            v.x = std::remainder(
                                glm::degrees(2.f * std::atan2(glm::dot(glm::vec3(q.x, q.y, q.z), axis), q.w)), 360.f);
                            break;
                        case PoseSource::Rotation:
                            v = {q.x, q.y, q.z, q.w};
                            break;
                        case PoseSource::Translation:
                            v.x = glm::dot(local.Translation, axis);
                            break;
                        default:
                            break;
                    }
                }
            }
            Solve(d, r);
            if (r.Degenerate)
            {
                Warning = "Degenerate samples: ";
                Warning += d.Name;
            }
            for (size_t k = 0; k < d.Outputs.size(); k++)
            {
                auto& o = d.Outputs[k];
                if (o.Clamp)
                    r.Outputs[k] = std::clamp(r.Outputs[k], o.Lower, std::max(o.Lower, o.Upper));
            }
        }
        bool   dirty    = false;
        auto*  material = root && root->HasComponent<MaterialParameterDriversComponent>() ?
                              &root->GetComponent<MaterialParameterDriversComponent>() :
                              nullptr;
        size_t used     = 0;
        for (auto index : Order)
            for (size_t k = 0; k < Drivers[index].Outputs.size(); k++)
            {
                auto& o     = Drivers[index].Outputs[k];
                float value = Live[index].Outputs[k];
                if (o.Kind == PoseTarget::Parameter)
                {
                    if (player)
                        player->DriveParameter(o.Target, value, o.Replace);
                }
                else if (o.Kind == PoseTarget::Material)
                {
                    if (material)
                    {
                        auto& list = material->PoseOverrides;
                        if (used == list.size())
                            list.emplace_back();
                        list[used].first    = o.Target;
                        list[used++].second = {value, o.Replace};
                    }
                }
                else if (o.Kind == PoseTarget::Shape)
                {
                    auto key = s.FindShapeKey(o.Target);
                    if (size_t(key) < pose.MorphWeights.size())
                    {
                        auto& w = pose.MorphWeights[key];
                        w       = o.Replace ? value : w + value;
                    }
                }
                else
                {
                    auto bone = s.FindJoint(o.Target);
                    if (size_t(bone) >= pose.Local.size())
                        continue;
                    auto& local = pose.Local[bone];
                    dirty       = true;
                    if (o.Kind == PoseTarget::Rotation)
                        local.Rotation =
                            glm::normalize(local.Rotation * glm::angleAxis(glm::radians(value), Unit(o.Axis)));
                    else
                        local.Translation += Unit(o.Axis) * value;
                }
            }
        if (material)
            material->PoseOverrides.resize(used);
        if (dirty)
            BuildModelPose(s, pose);
    }
} // namespace Kans
