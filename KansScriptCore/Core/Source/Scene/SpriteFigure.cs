namespace Kans;

public static class SpriteFigure
{
    public static SpriteRenderer? FindPart(this Animator figure, string category)
    {
        foreach (var child in figure.Entity.Transform.Children)
            if (child.Entity.Active && child.Entity.Name == category && child.Entity.TryGetComponent<SpriteRenderer>(out var part))
                return part;
        return null;
    }

    public static bool SetPart(this Animator figure, string category, string name)
    {
        foreach (var child in figure.Entity.Transform.Children)
        {
            var slot = child.Entity;
            if (slot.Name != category || !slot.TryGetComponent<SpriteAnimator>(out var variants) ||
                !variants.TryPlay(name)) continue;

            foreach (var sibling in figure.Entity.Transform.Children)
                if (sibling.Entity.Name == category && sibling.Entity.TryGetComponent<SpriteAnimator>(out _))
                    sibling.Entity.Active = sibling.Entity.ID == slot.ID;
            return true;
        }
        return false;
    }

    public static MultiParentConstraintSourceView Attach(this Animator figure, Entity item, string bone)
    {
        var constraint = item.GetComponent<MultiParentConstraint>() ?? item.AddComponent<MultiParentConstraint>();
        if (constraint.Sources.Count == 0) constraint.MaintainOffset = false;
        var source = constraint.Sources.Add(figure.Entity);
        source.Joint = bone;
        return source;
    }
}
