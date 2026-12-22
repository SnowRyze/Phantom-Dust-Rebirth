// pdnet-hand: Xbox Live's names. The scoreboard (FUN_1400e1110) asks for People on a Friends view and Favorite on a Favorites
// view, and passes the name on as the social group; an empty one made the Tournament item (Ratings - Friends) look like the
// Global board.
#include "xsapi_pch.h"
#include "Social.SocialGroupConstants.h"


namespace winrt::Microsoft::Xbox::Services::Social::implementation
{
    hstring SocialGroupConstants::Favorite()
    {
        return L"Favorite";
    }
    hstring SocialGroupConstants::People()
    {
        return L"People";
    }
}
